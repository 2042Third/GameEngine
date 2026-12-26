#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;

	// An entity of a scene in memory whose component (an asset property, or a script field of asset type) names an asset.
	struct SceneEntityReference
	{
		UUID Entity = UUID::Null();
		std::string Name;
		std::string Component; // "MeshRenderer", "Script"
		std::string Property;  // "Material", or the script's "<Class>.<Field>"
		AssetHandle Asset = UUID::Null();
	};

	// What uses an asset: another asset whose recorded references name it, the edited scene in memory, or the project.
	struct AssetReferencer
	{
		AssetHandle Asset = UUID::Null(); // The referencing asset (null: the edited scene, never saved, or the project)
		AssetType Type = AssetType::None;
		std::string Path;                 // Its file (sub-assets: their parent's), relative to the asset directory; the project file's name
		std::string Name;                 // Sub-assets: their name in their file ("Material/0"); the project: what of it names them
		// The project: its start scene, its loading scene, the game's icon or a settings section names the assets.
		// ProjectSettings lists which ("startScene", "loadingScene", "gameIcon", section ids).
		bool Project = false;
		std::vector<std::string> ProjectSettings;
		// The edited scene: its entities that use the asset now (also when they differ from what its file holds).
		bool OpenScene = false;
		std::vector<SceneEntityReference> Entities;
	};

	// Who references assets, for the commands that delete them (asset.delete, asset.deleteFolder), asset.findReferences and the
	// Content Browser's delete confirmation: the index of recorded references of the project's assets
	// (EditorAssetManager::GetReferencers), a walk of the edited scene's components, so that unsaved uses count too, and the
	// project itself (its start and loading scenes and the assets its settings sections name).
	namespace AssetReferences
	{

		// The referencers of any of `targets` that are not in `ignored` (what goes with the targets, e.g. the other assets of
		// a folder that is deleted, or a model's own sub-assets). The edited scene is reported from memory: with the entities
		// that use the targets, and also when its file does not show them yet. Sub-assets that reference come with their file.
		// The project comes first when it names a target.
		std::vector<AssetReferencer> Find(EditorContext& context, const std::vector<AssetHandle>& targets, const std::unordered_set<AssetHandle>& ignored);
		// Those of `files` that another asset's recorded references or the project name (or one of their sub-assets), also when
		// they are not in the project now (in the trash).
		std::unordered_set<AssetHandle> FindUsedOnDisk(const EditorContext& context, const std::vector<AssetHandle>& files);
		// Those of `targets` that nothing uses: no asset on the disk (the edited scene as it was saved included), not the project,
		// and no entity of the scenes held open (the edited one, the one parked behind an edited prefab). Looks through those
		// scenes once, and only for targets that nothing else uses.
		std::vector<AssetHandle> FindUnused(EditorContext& context, const std::vector<AssetHandle>& targets);
		// The targets with the sub-assets of those that are files (a model's meshes, materials and textures), which go with them;
		// a target that is a sub-asset stands alone.
		std::vector<AssetHandle> WithSubAssets(const EditorContext& context, const std::vector<AssetHandle>& targets);

		// The entities of a scene that use any of the assets: every asset property of every registered component and every
		// script field of asset type, at most `limit` of them.
		std::vector<SceneEntityReference> FindInScene(Scene& scene, const std::unordered_set<AssetHandle>& assets, size_t limit = 1000);
		// The same for some entities of it (those that no longer exist name nothing).
		std::vector<SceneEntityReference> FindInEntities(Scene& scene, std::span<const UUID> entities, const std::unordered_set<AssetHandle>& assets);

		// [{"asset", "path", "type", "name"?, "openScene"?, "entities"?: [{"id", "name", "component", "property", "asset"}],
		// "project"?, "settings"?}]; the project's type is "Project".
		nlohmann::json ToJson(const std::vector<AssetReferencer>& referencers);
		// "Scenes/Main.stscene (open: Ground), Prefabs/Crate.stprefab and 3 more", for messages.
		std::string Describe(const std::vector<AssetReferencer>& referencers, size_t maxNames = 4);

	}

}
