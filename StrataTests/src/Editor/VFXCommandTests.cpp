#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ParticleSystemEdit.h"
#include "Editor/PlacementPreview.h"
#include "Editor/VFXPreview.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Renderer/DebugDraw.h>
#include <Strata/Renderer/TransientLights.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/EffectsSystem.h>
#include <Strata/VFX/ParticleWorld.h>
#include <Strata/VFX/VFXComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/VFX/ParticleModules.h>
#include <Strata/VFX/ParticleSystemAsset.h>
#include <Strata/Renderer/RendererComponents.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr std::chrono::minutes c_SaveTimeout { 5 };

	// The flipbooks of the presets (Presets/VFX/Flipbooks), by the handles their .meta files hold.
	const AssetHandle c_FlameFlipbook(0xF9E15343318C3AD2ull);
	const AssetHandle c_SmokeFlipbook(0xD8AAD265A7032405ull);
	const AssetHandle c_SmokeNormals(0xBAA7431A8109E5D4ull);

	EditorContextSpecification MakeSpecification(const std::filesystem::path& presetsDirectory)
	{
		EditorContextSpecification specification { false };
		specification.PresetsDirectory = presetsDirectory;
		return specification;
	}

	// The Fire preset's content without its textures: what the tests of commands that need no flipbooks start from, so that
	// they import none.
	nlohmann::json MakeUntexturedFire(const std::filesystem::path& presetsDirectory)
	{
		std::string error;
		std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(presetsDirectory, "Fire", &error);
		REQUIRE_MESSAGE(content.has_value(), error);
		for (nlohmann::json& emitter : (*content)["Emitters"])
		{
			emitter["Renderer"]["Texture"] = UUIDToJson(UUID::Null());
			emitter["Renderer"]["NormalMap"] = UUIDToJson(UUID::Null());
		}
		return *content;
	}

	// How VFXProject's project starts.
	enum class StartingFire
	{
		None,       // No effect
		Untextured, // The Fire preset without its textures, from content (no flipbook is imported)
		Preset      // The Fire preset, with its flipbooks in Effects/Flipbooks
	};

	// An editor with a project holding a Fire as "Effects/Fire.stparticles" (see StartingFire). The presets are the editor's
	// (beside the executable) unless a directory is given.
	struct VFXProject
	{
		EditorContext Context;
		EditorCommandRegistry Commands;
		std::filesystem::path Directory;
		AssetHandle Fire = UUID::Null();
		std::filesystem::path FireFile;
		nlohmann::json FireContent; // What vfx.create was given (the preset's content for Preset)
		nlohmann::json FireCreated;

		explicit VFXProject(const std::string& name, StartingFire fire = StartingFire::Untextured, const std::filesystem::path& presetsDirectory = {})
			: Context(MakeSpecification(presetsDirectory)), Directory(CreateTemporaryDirectory(name) / "Game")
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(Directory) }, { "name", "Game" } });
			if (fire == StartingFire::None)
				return;
			if (fire == StartingFire::Preset)
			{
				FireContent = *ParticleSystemEdit::MakePresetContent(Context.GetPresetsDirectory(), "Fire");
				FireCreated = Run("vfx.create", { { "path", "Effects/Fire" }, { "preset", "Fire" } });
			}
			else
			{
				FireContent = MakeUntexturedFire(Context.GetPresetsDirectory());
				FireCreated = Run("vfx.create", { { "path", "Effects/Fire" }, { "content", FireContent } });
			}
			Fire = *UUIDFromJson(FireCreated["asset"]);
			FireFile = Context.GetAssetManager()->GetAbsolutePath(Fire);
		}

		// Whether the project's asset directory has the folder (relative, '/' separators), on disk and in the index.
		bool HasFolder(const std::string& folder)
		{
			const bool indexed = Context.GetAssetManager()->HasFolder(folder);
			CHECK(indexed == std::filesystem::is_directory(Directory / "Assets" / FileSystem::FromUTF8(folder)));
			return indexed;
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Try(std::string_view name, const nlohmann::json& parameters)
		{
			return CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}

		void FinishSaves()
		{
			REQUIRE(WaitUntil([&]()
			{
				Context.Update(Timestep(1.0f / 60.0f));
				return !Context.HasSavesInFlight();
			}, c_SaveTimeout));
		}

		std::string ReadFile(const std::filesystem::path& file)
		{
			FinishSaves();
			const std::optional<std::string> text = FileSystem::ReadText(file);
			REQUIRE(text.has_value());
			return *text;
		}

		// An entity of the edited scene playing `effect` (asset.place makes these; here the component is added directly).
		UUID CreateEffectEntity(AssetHandle effect, const glm::vec3& position = glm::vec3(0.0f))
		{
			const UUID id = *UUIDFromJson(Run("entity.create", { { "name", "Effect" } })["id"]);
			Entity entity = Context.GetEditScene()->GetEntityByUUID(id);
			entity.AddComponent<ParticleSystemComponent>().Effect = effect;
			entity.GetComponent<TransformComponent>().Translation = position;
			entity.MarkModified<TransformComponent>();
			return id;
		}

		// Frames of the editor until `done` holds.
		template<typename Condition>
		void UpdateUntil(Condition&& done)
		{
			REQUIRE(WaitUntil([&]()
			{
				Context.Update(Timestep(1.0f / 60.0f));
				return done();
			}, c_SaveTimeout));
		}

		// The effect as loaded (what scenes play).
		Ref<ParticleSystemAsset> Loaded(AssetHandle handle)
		{
			Ref<ParticleSystemAsset> asset = AssetManager::LoadAssetSync<ParticleSystemAsset>(handle);
			REQUIRE(asset);
			return asset;
		}
	};

	const nlohmann::json& FindModule(const nlohmann::json& content, size_t emitter, std::string_view type)
	{
		for (const nlohmann::json& module : content["Emitters"][emitter]["Modules"])
		{
			if (module["Type"] == type)
				return module;
		}
		FAIL("The emitter has no ", type, " module");
		static const nlohmann::json s_None;
		return s_None;
	}

}

TEST_SUITE("Editor.VFX")
{
	TEST_CASE("Every preset bakes without warnings, differs from the others and, but Empty and Sparks, draws flipbooks the presets hold")
	{
		// The editor's presets as built (Presets/ beside the executable), which are the repository's.
		const std::filesystem::path presets = EditorContext::GetDefaultPresetsDirectory();
		const std::filesystem::path source = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Presets";
		std::vector<std::string> documents;
		for (const std::string_view preset : ParticleSystemEdit::GetPresetNames())
		{
			INFO(std::string(preset));
			std::string error;
			const std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(presets, preset, &error);
			INFO(error);
			REQUIRE(content.has_value());
			std::vector<std::string> warnings;
			const std::optional<std::string> document = ParticleSystemEdit::BuildDocument(*content, &error, &warnings);
			REQUIRE(document.has_value());
			CHECK(warnings.empty());
			CHECK(std::find(documents.begin(), documents.end(), *document) == documents.end());
			documents.push_back(*document);
			const std::optional<std::vector<ParticleSystemEdit::PresetFlipbook>> flipbooks = ParticleSystemEdit::FindPresetFlipbooks(presets, *content, &error);
			REQUIRE(flipbooks.has_value());
			if (preset == "Empty")
			{
				CHECK(flipbooks->empty());
				continue;
			}
			// Textured (Sparks' few puffs draw the untextured shape), and stored in the canonical form vfx.get shows (so the file
			// reads as what the editor writes).
			CHECK(flipbooks->empty() == (preset == "Sparks"));
			const std::filesystem::path file = ParticleSystemEdit::GetPresetFile(presets, preset);
			CHECK(FileSystem::ReadText(file) == document);
			CHECK(FileSystem::ReadText(ParticleSystemEdit::GetPresetFile(source, preset)) == document);
		}
		// Empty too is in the canonical form (what MatchesPresetContent compares).
		const std::optional<nlohmann::json> empty = ParticleSystemEdit::MakePresetContent(presets, "Empty");
		REQUIRE(empty.has_value());
		const std::optional<ParticleSystemData> emptyData = ParticleSystemAsset::DataFromJson(*empty, ParticleModuleRegistry::GetProcessRegistry(), nullptr);
		REQUIRE(emptyData.has_value());
		CHECK(ParticleSystemAsset::DataToJson(*emptyData, ParticleModuleRegistry::GetProcessRegistry()) == *empty);
		CHECK(ParticleSystemEdit::FindPresetName("fire") == "Fire");
		CHECK(ParticleSystemEdit::MakePresetContent(presets, "fire").has_value());
		std::string error;
		CHECK_FALSE(ParticleSystemEdit::MakePresetContent(presets, "Rain", &error).has_value());
		CHECK(error.find("no preset") != std::string::npos);
		// Without the presets' files only Empty is made; the others say what is missing.
		const std::filesystem::path none = CreateTemporaryDirectory("VFXNoPresets");
		CHECK(ParticleSystemEdit::MakePresetContent(none, "Empty").has_value());
		CHECK_FALSE(ParticleSystemEdit::MakePresetContent(none, "Fire", &error).has_value());
		CHECK(error.find("missing") != std::string::npos);
	}

	TEST_CASE("A preset's flipbooks come into the project with their handles and import settings, one undo step with the effect")
	{
		VFXProject project("VFXPresetFlipbooks", StartingFire::Preset);
		EditorAssetManager& assets = *project.Context.GetAssetManager();
		CHECK(project.FireCreated["flipbooks"] == nlohmann::json({ "Effects/Flipbooks/Flame_mask.png", "Effects/Flipbooks/Smoke_mask.png",
			"Effects/Flipbooks/Smoke_nor_gl.png" }));
		for (const AssetHandle flipbook : { c_FlameFlipbook, c_SmokeFlipbook, c_SmokeNormals })
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(flipbook);
			REQUIRE(metadata.has_value());
			CHECK(metadata->Type == AssetType::Texture);
			CHECK(assets.GetImportInfo(flipbook).Imported);
			CHECK(assets.GetImportSettings(flipbook)["FlipbookColumns"] == 8);
			CHECK(assets.GetImportSettings(flipbook)["Wrap"] == "Clamp");
		}
		CHECK(assets.GetImportSettings(c_FlameFlipbook)["Usage"] == "Data");
		CHECK(assets.GetImportSettings(c_SmokeNormals)["Usage"] == "NormalMap");
		CHECK(project.Loaded(project.Fire)->GetData().Emitters.size() == 3);
		CHECK_FALSE(project.Context.IsSceneModified());

		// One step: undo moves the effect and its flipbooks to the trash and removes the folders the copy made (the asset tree
		// is as before), redo brings them back with their handles.
		const std::filesystem::path flame = assets.GetAbsolutePath(c_FlameFlipbook);
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Create Effects/Fire.stparticles");
		project.Run("edit.undo");
		CHECK_FALSE(FileSystem::Exists(project.FireFile));
		CHECK_FALSE(FileSystem::Exists(flame));
		CHECK_FALSE(assets.GetMetadata(c_SmokeNormals).has_value());
		CHECK_FALSE(project.HasFolder("Effects/Flipbooks"));
		CHECK_FALSE(project.HasFolder("Effects"));
		CHECK_FALSE(project.Context.GetUndoStack().CanUndo());
		project.Run("edit.redo");
		CHECK(FileSystem::Exists(project.FireFile));
		CHECK(FileSystem::Exists(flame));
		CHECK(assets.GetMetadata(c_SmokeNormals).has_value());
		CHECK(project.HasFolder("Effects/Flipbooks"));

		// A preset whose flipbooks the project has copies none: Smoke and Dust draw the smoke's flipbook.
		const nlohmann::json smoke = project.Run("vfx.create", { { "path", "Effects/Smoke" }, { "preset", "Smoke" } });
		CHECK(smoke["flipbooks"].empty());
		const nlohmann::json dust = project.Run("vfx.addPreset", { { "preset", "Dust" } });
		CHECK(dust["created"] == true);
		CHECK(dust["flipbooks"].empty());
		CHECK_FALSE(FileSystem::Exists(project.Directory / "Assets" / "Effects" / "Flipbooks" / "Smoke_mask (1).png"));
	}

	TEST_CASE("Two presets placed in one frame share the import of the flipbooks both draw")
	{
		VFXProject project("VFXPresetFlipbooksTwice", StartingFire::None);
		EditorCommandResult fire = project.Commands.Execute(project.Context, "vfx.addPreset", { { "preset", "Fire" } });
		EditorCommandResult smoke = project.Commands.Execute(project.Context, "vfx.addPreset", { { "preset", "Smoke" }, { "translation", { 2, 0, 0 } } });
		REQUIRE(fire.IsPending());
		REQUIRE(smoke.IsPending());
		const EditorCommandResult fireDone = CompleteCommand(project.Context, std::move(fire));
		const EditorCommandResult smokeDone = CompleteCommand(project.Context, std::move(smoke));
		REQUIRE_MESSAGE(fireDone.Success, fireDone.Error);
		REQUIRE_MESSAGE(smokeDone.Success, smokeDone.Error);
		CHECK(fireDone.Value["flipbooks"].size() == 3);
		CHECK(smokeDone.Value["flipbooks"].empty());
		project.FinishSaves();
		std::vector<std::string> flipbooks;
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(project.Directory / "Assets" / "Effects" / "Flipbooks"))
			flipbooks.push_back(FileSystem::ToUTF8(entry.path().filename()));
		std::sort(flipbooks.begin(), flipbooks.end());
		CHECK(flipbooks == std::vector<std::string> { "Flame_mask.png", "Flame_mask.png.meta", "Smoke_mask.png", "Smoke_mask.png.meta", "Smoke_nor_gl.png",
			"Smoke_nor_gl.png.meta" });
		// Each placement is one step: undoing the smoke leaves the fire's flipbooks.
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Add Smoke");
		project.Run("edit.undo");
		CHECK(project.Context.GetAssetManager()->GetMetadata(c_SmokeFlipbook).has_value());
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Add Fire");
		project.Run("edit.undo");
		project.FinishSaves();
		CHECK_FALSE(project.Context.GetAssetManager()->GetMetadata(c_SmokeFlipbook).has_value());
		CHECK_FALSE(project.HasFolder("Effects"));
		CHECK_FALSE(project.Context.GetUndoStack().CanUndo());
	}

	TEST_CASE("A preset whose flipbook the editor's presets lack is refused, leaving nothing behind")
	{
		// A copy of the editor's presets without the flame's flipbook.
		const std::filesystem::path presets = CreateTemporaryDirectory("VFXPresetsIncomplete") / "Presets";
		std::filesystem::copy(EditorContext::GetDefaultPresetsDirectory(), presets, std::filesystem::copy_options::recursive);
		REQUIRE(std::filesystem::remove(presets / "VFX" / "Flipbooks" / "Flame_mask.png.meta"));
		VFXProject project("VFXPresetMissingFlipbook", StartingFire::None, presets);
		const EditorCommandResult refused = project.Try("vfx.addPreset", { { "preset", "Fire" } });
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error.find("F9E15343318C3AD2") != std::string::npos);
		CHECK_FALSE(project.Try("vfx.create", { { "path", "Effects/Fire" }, { "preset", "Fire" } }).Success);
		project.FinishSaves();
		CHECK_FALSE(FileSystem::Exists(project.Directory / "Assets" / "Effects"));
		CHECK_FALSE(project.Context.GetUndoStack().CanUndo());
		// What it lacks nothing of still comes: the smoke's flipbooks are there.
		const nlohmann::json smoke = project.Run("vfx.addPreset", { { "preset", "Smoke" } });
		CHECK(smoke["flipbooks"].size() == 2);
	}

	TEST_CASE("A preset flipbook that fails to import leaves every flipbook that came in to one undo step, which takes them all back")
	{
		// A copy of the editor's presets whose smoke flipbook (the second of Fire's three) is no PNG, its .meta kept.
		const std::filesystem::path presets = CreateTemporaryDirectory("VFXPresetsDamaged") / "Presets";
		std::filesystem::copy(EditorContext::GetDefaultPresetsDirectory(), presets, std::filesystem::copy_options::recursive);
		REQUIRE(FileSystem::WriteText(presets / "VFX" / "Flipbooks" / "Smoke_mask.png", "not a PNG"));
		VFXProject project("VFXPresetDamagedFlipbook", StartingFire::None, presets);
		EditorAssetManager& assets = *project.Context.GetAssetManager();
		const size_t entities = project.Context.GetEditScene()->GetEntityCount();
		const EditorCommandResult refused = project.Try("vfx.addPreset", { { "preset", "Fire" } });
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error.find("Smoke_mask.png") != std::string::npos);
		project.FinishSaves();
		// The flipbooks before and after the failed one came in, and the effect was not written.
		CHECK(assets.GetMetadata(c_FlameFlipbook).has_value());
		CHECK(assets.GetMetadata(c_SmokeNormals).has_value());
		CHECK_FALSE(assets.GetMetadata(c_SmokeFlipbook).has_value());
		CHECK_FALSE(FileSystem::Exists(project.Directory / "Assets" / "Effects" / "Fire.stparticles"));
		CHECK(project.Context.GetEditScene()->GetEntityCount() == entities);
		// One step holds both, and the folders: undo leaves the asset tree as it was.
		REQUIRE(project.Context.GetUndoStack().GetCount() == 1);
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Copy the flipbooks of Effects/Fire.stparticles");
		project.Run("edit.undo");
		CHECK_FALSE(assets.GetMetadata(c_FlameFlipbook).has_value());
		CHECK_FALSE(assets.GetMetadata(c_SmokeNormals).has_value());
		CHECK_FALSE(project.HasFolder("Effects"));
	}

	TEST_CASE("A placed Fire lights through its effect, and a reused effect whose flipbooks were removed brings them back, one undo step each")
	{
		VFXProject project("VFXFireLight", StartingFire::Preset);
		EditorAssetManager& assets = *project.Context.GetAssetManager();
		const size_t entities = project.Context.GetEditScene()->GetEntityCount();
		const nlohmann::json placed = project.Run("vfx.addPreset", { { "preset", "Fire" }, { "translation", { 2, 0, 0 } } });
		CHECK(placed["created"] == false);
		CHECK(placed["flipbooks"].empty());
		const Entity fire = project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(placed["id"]));
		REQUIRE(fire);
		// The light is the effect's own (its Flames' Light module: warm, flickering, shadowed, 1.2 m up): no child entity.
		CHECK_FALSE(placed.contains("light"));
		CHECK(fire.GetChildren().empty());
		const Ref<const ParticleSystemAsset> effect = project.Loaded(project.Fire);
		REQUIRE(effect);
		const std::vector<ParticleEmitterLight>& lights = effect->GetEmitterLights();
		REQUIRE(lights.size() == 3);
		CHECK(lights[0].Enabled);
		CHECK(lights[0].CastShadows);
		CHECK(lights[0].Flicker > 0.0f);
		CHECK(lights[0].Offset == glm::vec3(0.0f, 1.2f, 0.0f));
		CHECK(lights[0].Intensity.A == doctest::Approx(600.0f));
		CHECK_FALSE(lights[1].Enabled);
		CHECK_FALSE(lights[2].Enabled);
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Add Fire");
		const size_t steps = project.Context.GetUndoStack().GetCount();
		project.Run("edit.undo");
		CHECK(project.Context.GetEditScene()->GetEntityCount() == entities);
		project.Run("edit.redo");
		CHECK(project.Context.GetEditScene()->GetEntityCount() == entities + 1);

		// The flame's flipbook trashed (forced: the effect uses it): the next Fire reuses the effect and brings the flipbook
		// back with its handle, in the placement's step.
		const std::filesystem::path flame = assets.GetAbsolutePath(c_FlameFlipbook);
		project.Run("asset.delete", { { "asset", UUIDToJson(c_FlameFlipbook) }, { "force", true } });
		REQUIRE_FALSE(assets.GetMetadata(c_FlameFlipbook).has_value());
		const nlohmann::json again = project.Run("vfx.addPreset", { { "preset", "Fire" } });
		CHECK(again["created"] == false);
		CHECK(*UUIDFromJson(again["asset"]) == project.Fire);
		CHECK(again["flipbooks"] == nlohmann::json({ "Effects/Flipbooks/Flame_mask.png" }));
		CHECK(assets.GetMetadata(c_FlameFlipbook).has_value());
		CHECK(FileSystem::Exists(flame));
		CHECK(project.Context.GetUndoStack().GetCount() == steps + 2);
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Add Fire");
		project.Run("edit.undo");
		CHECK_FALSE(assets.GetMetadata(c_FlameFlipbook).has_value());
		CHECK(project.Context.GetEditScene()->GetEntityCount() == entities + 1);
	}

	TEST_CASE("vfx.create writes the preset's document in the background, never over a file, and undo trashes it")
	{
		VFXProject project("VFXCreate", StartingFire::Preset);
		CHECK(project.FireFile.filename() == "Fire.stparticles");
		const std::optional<nlohmann::json> written = JsonUtils::Parse(project.ReadFile(project.FireFile));
		REQUIRE(written.has_value());
		CHECK((*written)["ParticleSystem"]["Emitters"].size() == 3);
		CHECK(project.Loaded(project.Fire)->GetData().Emitters[0].Name == "Flames");
		CHECK_FALSE(project.Context.IsSceneModified());

		// The path holds a file: refused, the file unchanged.
		const std::string before = project.ReadFile(project.FireFile);
		const EditorCommandResult again = project.Try("vfx.create", { { "path", "Effects/Fire.stparticles" }, { "preset", "Smoke" } });
		CHECK_FALSE(again.Success);
		CHECK(project.ReadFile(project.FireFile) == before);

		// Invalid requests change nothing.
		CHECK(project.Try("vfx.create", { { "path", "Effects/Rain" }, { "preset", "Rain" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Try("vfx.create", { { "path", "Effects/Bad.stmat" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Try("vfx.create", { { "path", "Effects/Bad" }, { "content", { { "Emitters", 3 } } } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK_FALSE(FileSystem::Exists(project.Directory / "Assets" / "Effects" / "Rain.stparticles"));

		// A step of its own: undo moves it to the trash, redo brings it back with its handle.
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Create Effects/Fire.stparticles");
		project.Run("edit.undo");
		CHECK_FALSE(FileSystem::Exists(project.FireFile));
		project.Run("edit.redo");
		CHECK(FileSystem::Exists(project.FireFile));
		CHECK(project.Context.GetAssetManager()->GetMetadata(project.Fire).has_value());
	}

	TEST_CASE("vfx.set changes a module's fields with one undo step, clamped, and the loaded effect follows")
	{
		VFXProject project("VFXSet");
		const size_t steps = project.Context.GetUndoStack().GetCount();
		// The Fire preset's own rate, which undo brings back (the preset's values are tuned in Presets/VFX).
		const float presetRate = std::get<ParticleValue>(project.Loaded(project.Fire)->GetData().Emitters[0].FindModule("Spawn")->Fields[0]).Min;
		REQUIRE(presetRate != doctest::Approx(80.0f));
		const nlohmann::json result = project.Run("vfx.set", { { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Spawn" },
			{ "properties", { { "Rate", 80 } } } });
		CHECK(result["saved"] == true);
		CHECK(FindModule(result["content"], 0, "Spawn")["Rate"] == 80);
		CHECK(project.Context.GetUndoStack().GetCount() == steps + 1);
		CHECK_FALSE(project.Context.IsSceneModified());
		CHECK(project.ReadFile(project.FireFile).find("\"Rate\": 80") != std::string::npos);
		const ParticleModuleData* spawn = project.Loaded(project.Fire)->GetData().Emitters[0].FindModule("Spawn");
		REQUIRE(spawn);
		CHECK(std::get<ParticleValue>(spawn->Fields[0]).Min == doctest::Approx(80.0f));

		// Sections, the emitter's own values and the effect's; numbers outside a field's range are clamped.
		project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "emitter", "0" }, { "module", "Renderer" },
			{ "properties", { { "Blend", 5 }, { "Mode", "Stretched" } } } });
		project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "emitter", "Smoke" }, { "properties", { { "Enabled", false } } } });
		const nlohmann::json effect = project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) },
			{ "properties", { { "Seed", 9 }, { "Bounds", { { "Extents", { 2, 3, 2 } } } } } } });
		CHECK(effect["content"]["Emitters"][0]["Renderer"]["Blend"] == 1);
		CHECK(effect["content"]["Emitters"][0]["Renderer"]["Mode"] == "Stretched");
		CHECK(effect["content"]["Emitters"][2]["Enabled"] == false);
		CHECK(effect["content"]["Seed"] == 9);
		CHECK(effect["content"]["Bounds"]["Extents"] == nlohmann::json { 2, 3, 2 });
		CHECK(project.Context.GetUndoStack().GetCount() == steps + 4);

		// Undo writes the document back as it was.
		project.Run("edit.undo");
		project.Run("edit.undo");
		project.Run("edit.undo");
		project.Run("edit.undo");
		CHECK(project.ReadFile(project.FireFile).find(fmt::format("\"Rate\": {}", presetRate)) != std::string::npos);
		CHECK(std::get<ParticleValue>(project.Loaded(project.Fire)->GetData().Emitters[0].FindModule("Spawn")->Fields[0]).Min == doctest::Approx(presetRate));
	}

	TEST_CASE("While the game plays, vfx.set's step is undone and redone at once: the loaded effect and its file follow")
	{
		VFXProject project("VFXSetPlaying");
		const float presetRate = std::get<ParticleValue>(project.Loaded(project.Fire)->GetData().Emitters[0].FindModule("Spawn")->Fields[0]).Min;
		REQUIRE(presetRate != doctest::Approx(80.0f));
		const std::string before = project.ReadFile(project.FireFile);
		project.Run("play.start", { { "build", false } });
		REQUIRE(project.Context.IsPlaying());

		project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "emitter", "Flames" }, { "module", "Spawn" }, { "properties", { { "Rate", 80 } } } });
		const std::string after = project.ReadFile(project.FireFile);
		CHECK(after != before);
		auto rate = [&project]() { return std::get<ParticleValue>(project.Loaded(project.Fire)->GetData().Emitters[0].FindModule("Spawn")->Fields[0]).Min; };

		// The game plays the loaded effect: undo and redo replace it while it runs, and save the file through the saver.
		CHECK(project.Context.CanUndo());
		project.Run("edit.undo");
		CHECK(rate() == doctest::Approx(presetRate));
		CHECK(project.ReadFile(project.FireFile) == before);
		CHECK(project.Context.CanRedo());
		project.Run("edit.redo");
		CHECK(rate() == doctest::Approx(80.0f));
		CHECK(project.ReadFile(project.FireFile) == after);
		CHECK_FALSE(project.Context.IsSceneModified());
		project.Run("play.stop");
		CHECK(rate() == doctest::Approx(80.0f));
	}

	TEST_CASE("vfx.set refuses what an effect does not take, changing nothing")
	{
		VFXProject project("VFXSetInvalid");
		project.Run("material.create", { { "path", "Materials/Red.stmat" } });
		const std::string before = project.ReadFile(project.FireFile);
		const size_t steps = project.Context.GetUndoStack().GetCount();
		const nlohmann::json requests[] = {
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Spawn" }, { "properties", { { "Speed", 1 } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Spawn" }, { "properties", { { "Rate", "fast" } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Wind" }, { "properties", { { "Rate", 1 } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Embers" }, { "module", "Spawn" }, { "properties", { { "Rate", 1 } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Rain" }, { "properties", { { "Enabled", false } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "properties", { { "Name", "Smoke" } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "properties", { { "Gravity", 1 } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Renderer" }, { "properties", { { "Mode", "Ribbon" } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Renderer" }, { "properties", { { "Texture", "Materials/Red.stmat" } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Renderer" }, { "properties", { { "Texture", "Textures/None.png" } } } },
			{ { "asset", "Effects/Fire.stparticles" }, { "emitter", "Flames" }, { "module", "Spawn" }, { "properties", { { "Rate", { { "Constant", 1 }, { "Parameter", "Missing" } } } } } },
			{ { "asset", "Materials/Red.stmat" }, { "emitter", "Flames" }, { "module", "Spawn" }, { "properties", { { "Rate", 1 } } } },
		};
		for (const nlohmann::json& request : requests)
		{
			INFO(request.dump());
			const EditorCommandResult result = project.Try("vfx.set", request);
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
		}
		CHECK(project.Context.GetUndoStack().GetCount() == steps);
		CHECK(project.ReadFile(project.FireFile) == before);
	}

	TEST_CASE("vfx.set with save false previews in the loaded effect until a saving edit")
	{
		VFXProject project("VFXPreviewEdit");
		const std::string before = project.ReadFile(project.FireFile);
		const size_t steps = project.Context.GetUndoStack().GetCount();
		const float presetEmission = project.Loaded(project.Fire)->GetEmitterParams()[0].Renderer.Emission;
		REQUIRE(presetEmission != doctest::Approx(20000.0f));
		const nlohmann::json previewed = project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "emitter", "Flames" }, { "module", "Renderer" },
			{ "properties", { { "Emission", 20000 } } }, { "save", false } });
		CHECK(previewed["saved"] == false);
		CHECK(project.Loaded(project.Fire)->GetEmitterParams()[0].Renderer.Emission == doctest::Approx(20000.0f));
		CHECK(project.ReadFile(project.FireFile) == before);
		CHECK(project.Context.GetUndoStack().GetCount() == steps);
		CHECK(project.Run("vfx.get", { { "asset", UUIDToJson(project.Fire) } })["saved"] == false);

		// Saving the value the file holds puts the loaded effect back: saved again, no step.
		const nlohmann::json restored = project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "emitter", "Flames" }, { "module", "Renderer" },
			{ "properties", { { "Emission", presetEmission } } } });
		CHECK(restored["saved"] == true);
		CHECK(project.Loaded(project.Fire)->GetEmitterParams()[0].Renderer.Emission == doctest::Approx(presetEmission));
		CHECK(project.Context.GetUndoStack().GetCount() == steps);
	}

	TEST_CASE("Emitters, modules and parameters are added, renamed and removed with their uses")
	{
		VFXProject project("VFXStructure");
		const AssetHandle fire = project.Fire;
		const nlohmann::json asset = UUIDToJson(fire);

		const nlohmann::json added = project.Run("vfx.addEmitter", { { "asset", asset }, { "copyOf", "Embers" } });
		CHECK(added["emitter"] == "Embers 2");
		CHECK(project.Run("vfx.addEmitter", { { "asset", asset } })["emitter"] == "Emitter");
		CHECK_FALSE(project.Try("vfx.addEmitter", { { "asset", asset }, { "name", "Flames" } }).Success);

		// Renaming an emitter renames the sub-emitter entries that spawn it.
		nlohmann::json renamed = project.Run("vfx.set", { { "asset", asset }, { "emitter", "Embers" }, { "properties", { { "Name", "Sparks" } } } });
		CHECK(FindModule(renamed["content"], 0, "SubEmitters")["Entries"][0]["Emitter"] == "Sparks");

		// Modules go where the registry orders them, once per type; sections stay.
		nlohmann::json withVelocity = project.Run("vfx.addModule", { { "asset", asset }, { "emitter", "Flames" }, { "module", "Velocity" } });
		const nlohmann::json& modules = withVelocity["content"]["Emitters"][0]["Modules"];
		CHECK(modules[3]["Type"] == "Velocity");
		CHECK(project.Try("vfx.addModule", { { "asset", asset }, { "emitter", "Flames" }, { "module", "Velocity" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Try("vfx.addModule", { { "asset", asset }, { "emitter", "Flames" }, { "module", "Renderer" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Try("vfx.removeModule", { { "asset", asset }, { "emitter", "Flames" }, { "module", "Simulation" } }).ErrorKind == EditorCommandError::InvalidParameters);
		const nlohmann::json withoutNoise = project.Run("vfx.removeModule", { { "asset", asset }, { "emitter", "Flames" }, { "module", "Noise" } });
		CHECK(std::find(withoutNoise["emitters"][0]["addableModules"].begin(), withoutNoise["emitters"][0]["addableModules"].end(), "Noise")
			!= withoutNoise["emitters"][0]["addableModules"].end());

		// Parameters: a value names one; removing it is refused while it does; renaming renames the uses.
		project.Run("vfx.setParameter", { { "asset", asset }, { "name", "Intensity" }, { "default", 2 } });
		project.Run("vfx.set", { { "asset", asset }, { "emitter", "Flames" }, { "module", "Spawn" },
			{ "properties", { { "Rate", { { "Constant", 40 }, { "Parameter", "Intensity" } } } } } });
		CHECK(project.Try("vfx.setParameter", { { "asset", asset }, { "name", "Intensity" }, { "remove", true } }).ErrorKind == EditorCommandError::InvalidParameters);
		const nlohmann::json heat = project.Run("vfx.setParameter", { { "asset", asset }, { "name", "Intensity" }, { "rename", "Heat" } });
		CHECK(heat["content"]["Parameters"][0]["Name"] == "Heat");
		CHECK(FindModule(heat["content"], 0, "Spawn")["Rate"]["Parameter"] == "Heat");
		CHECK(project.Loaded(fire)->FindParameter("Heat").has_value());
		CHECK(project.Try("vfx.setParameter", { { "asset", asset }, { "name", "Heat" }, { "type", "Angle" } }).ErrorKind == EditorCommandError::InvalidParameters);

		// Removing an emitter drops the sub-emitter entries that spawned it; an effect keeps one emitter.
		const nlohmann::json removed = project.Run("vfx.removeEmitter", { { "asset", asset }, { "emitter", "Sparks" } });
		CHECK(FindModule(removed["content"], 0, "SubEmitters")["Entries"].empty());
		for (const char* emitter : { "Flames", "Smoke", "Embers 2" })
			project.Run("vfx.removeEmitter", { { "asset", asset }, { "emitter", emitter } });
		CHECK(project.Try("vfx.removeEmitter", { { "asset", asset }, { "emitter", "Emitter" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Loaded(fire)->GetData().Emitters.size() == 1);

		// Every one of them was a step: undoing them all gives the preset's document back.
		while (project.Context.GetUndoStack().GetUndoName() != "Create Effects/Fire.stparticles")
			project.Run("edit.undo");
		const std::optional<nlohmann::json> written = JsonUtils::Parse(project.ReadFile(project.FireFile));
		REQUIRE(written.has_value());
		CHECK(*ParticleSystemEdit::BuildDocument(project.FireContent) == JsonUtils::Dump(*written, 1, '\t') + "\n");
	}

	TEST_CASE("vfx.get describes the effect, its capacities and every module type")
	{
		VFXProject project("VFXGet");
		const nlohmann::json described = project.Run("vfx.get", { { "asset", "Effects/Fire.stparticles" }, { "modules", true } });
		CHECK(described["path"] == "Effects/Fire.stparticles");
		CHECK(described["saved"] == true);
		REQUIRE(described["emitters"].size() == 3);
		CHECK(described["emitters"][0]["name"] == "Flames");
		CHECK(described["emitters"][0]["derivedCapacity"].get<uint32_t>() > 0);
		CHECK(described["emitters"][0]["capacity"] == described["emitters"][0]["derivedCapacity"]);
		CHECK(described["warnings"].empty());
		const nlohmann::json& types = described["moduleTypes"];
		CHECK(types.size() == ParticleModuleRegistry::GetProcessRegistry().GetAll().size());
		CHECK(types[0].contains("schema"));
		CHECK_FALSE(project.Run("vfx.get", { { "asset", UUIDToJson(project.Fire) } })["moduleTypes"][0].contains("schema"));
		CHECK(project.Try("vfx.get", { { "asset", "Effects/Missing.stparticles" } }).ErrorKind == EditorCommandError::InvalidParameters);
	}
}

TEST_SUITE("Editor.VFX.Preview")
{
	TEST_CASE("Every effect of the edited scene plays by default, with nothing selected")
	{
		VFXProject project("VFXPreviewDefault");
		const UUID first = project.CreateEffectEntity(project.Fire);
		const UUID second = project.CreateEffectEntity(project.Fire, glm::vec3(5.0f, 0.0f, 0.0f));
		project.Run("selection.set", { { "entities", nlohmann::json::array() } });
		VFXPreview* preview = project.Context.FindVFXPreview();
		REQUIRE(preview);
		CHECK(preview->GetPlayAll());
		project.UpdateUntil([&]() { return preview->GetStatus().size() == 2 && preview->GetStatus()[0].Loaded && preview->GetStatus()[0].Time > 0.2; });
		CHECK(preview->FindInstance(first) != 0);
		CHECK(preview->FindInstance(second) != 0);
		const nlohmann::json state = project.Run("vfx.preview");
		CHECK(state["all"] == true);
		CHECK(state["effects"].size() == 2);
		const nlohmann::json stats = project.Run("vfx.stats");
		CHECK(stats["instances"] == 2);
		// The Fire's flames and smoke count their spawns; its embers spawn on the GPU (sub-emitter events), counted as null, not 0.
		for (const nlohmann::json& spawned : { state["effects"][0]["spawned"], stats["effects"][0]["spawned"] })
		{
			REQUIRE(spawned.size() == 3);
			CHECK(spawned[0].get<uint64_t>() > 0);
			CHECK(spawned[1].is_null());
			CHECK(spawned[2].is_number());
		}
	}

	TEST_CASE("A previewed Fire lights the edited scene through its Light module, and the light goes when the preview lets it go")
	{
		VFXProject project("VFXPreviewLight");
		const UUID entity = project.CreateEffectEntity(project.Fire, glm::vec3(2.0f, 0.0f, 0.0f));
		Scene& scene = *project.Context.GetEditScene();
		std::vector<TransientLight> lights;
		project.Run("vfx.preview", { { "entities", { UUIDToJson(entity) } }, { "action", "seek" }, { "time", 3.0 } });
		project.UpdateUntil([&]()
		{
			TransientLightRegistry::Gather(scene, lights);
			return lights.size() == 1;
		});
		REQUIRE(lights.size() == 1);
		CHECK(lights[0].Position.x == doctest::Approx(2.0f));
		CHECK(lights[0].Position.y == doctest::Approx(1.2f));
		CHECK(lights[0].Intensity > 0.0f);
		CHECK(lights[0].CastShadows);

		// Stopped (the preview clears its particles): dark at once.
		project.Run("vfx.preview", { { "action", "stop" } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		TransientLightRegistry::Gather(scene, lights);
		CHECK(lights.empty());

		// Playing again, then no longer previewed (Play All off, nothing selected or pinned): the instance goes, and its light
		// with it.
		project.Run("vfx.preview", { { "action", "play" } });
		project.UpdateUntil([&]()
		{
			TransientLightRegistry::Gather(scene, lights);
			return lights.size() == 1;
		});
		CHECK(lights.size() == 1);
		project.Run("selection.set", { { "entities", nlohmann::json::array() } });
		project.Run("vfx.preview", { { "all", false }, { "entities", nlohmann::json::array() } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		TransientLightRegistry::Gather(scene, lights);
		CHECK(lights.empty());
	}

	TEST_CASE("Selected effects play in the edited scene without changing it, and stop playing when deselected")
	{
		VFXProject project("VFXPreviewSelection");
		const UUID entity = project.CreateEffectEntity(project.Fire);
		const UUID other = project.CreateEffectEntity(project.Fire, glm::vec3(5.0f, 0.0f, 0.0f));
		const size_t steps = project.Context.GetUndoStack().GetCount();
		const uint64_t undoVersion = project.Context.GetUndoStack().GetVersion();
		VFXPreview* preview = project.Context.FindVFXPreview();
		REQUIRE(preview);
		// Only the selection's effects (Unity's model): Play All off.
		project.Run("vfx.preview", { { "all", false } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(preview->GetPreviewedCount() == 0);

		project.Run("selection.set", { { "entities", { UUIDToJson(entity) } } });
		project.UpdateUntil([&]() { return preview->GetStatus().size() == 1 && preview->GetStatus()[0].Loaded && preview->GetStatus()[0].Time > 0.5; });
		const VFXPreview::EffectStatus status = preview->GetStatus()[0];
		CHECK(status.Entity == entity);
		CHECK(status.InstanceState == ParticleInstanceState::Playing);
		CHECK(status.SpawnCounts.size() == 3);
		CHECK(status.SpawnCounts[0] > 0);
		CHECK(preview->IsAnimating());
		CHECK(preview->FindInstance(other) == 0);

		// Nothing of it is an edit: no step, the history as it was.
		CHECK(project.Context.GetUndoStack().GetCount() == steps);
		CHECK(project.Context.GetUndoStack().GetVersion() == undoVersion);

		project.Run("selection.set", { { "entities", nlohmann::json::array() } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(preview->GetPreviewedCount() == 0);
		CHECK_FALSE(preview->IsAnimating());
		CHECK(ParticleWorld::Find(*project.Context.GetEditScene())->GetInstanceCount() == 0);
	}

	TEST_CASE("vfx.preview seek re-simulates the same steps every time and pauses there")
	{
		VFXProject project("VFXPreviewSeek");
		const UUID entity = project.CreateEffectEntity(project.Fire);
		const nlohmann::json first = project.Run("vfx.preview", { { "entities", { UUIDToJson(entity) } }, { "action", "seek" }, { "time", 1.5 } });
		CHECK(first["state"] == "Paused");
		REQUIRE(first["effects"].size() == 1);
		CHECK(first["effects"][0]["time"].get<double>() == doctest::Approx(1.5).epsilon(0.02));
		CHECK(first["effects"][0]["spawned"][0].get<uint64_t>() > 0);

		// Frames while paused change nothing; playing on and seeking again gives the same counts.
		for (int frame = 0; frame < 10; frame++)
			project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(project.Run("vfx.preview")["effects"] == first["effects"]);
		project.Run("vfx.preview", { { "action", "play" } });
		for (int frame = 0; frame < 30; frame++)
			project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(project.Run("vfx.preview")["effects"][0]["time"].get<double>() > 1.6);
		const nlohmann::json second = project.Run("vfx.preview", { { "action", "seek" }, { "time", 1.5 } });
		CHECK(second["effects"] == first["effects"]);

		// Speed scales the effect's time; stop removes the particles and keeps the effect previewed.
		project.Run("vfx.preview", { { "action", "restart" }, { "speed", 0.5 } });
		for (int frame = 0; frame < 60; frame++)
			project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(project.Run("vfx.preview")["effects"][0]["time"].get<double>() == doctest::Approx(0.5).epsilon(0.1));
		const nlohmann::json stopped = project.Run("vfx.preview", { { "action", "stop" } });
		CHECK(stopped["state"] == "Stopped");
		CHECK(stopped["effects"][0]["state"] == "Stopped");
	}

	TEST_CASE("Playing right after a seek keeps the seek's records until played steps push them out")
	{
		// A view simulates the records when it draws (a headless editor's when it captures): playing before it drew them
		// must not drop them, or the effects start again from a few particles.
		VFXProject project("VFXPreviewSeekPlay");
		const UUID entity = project.CreateEffectEntity(project.Fire);
		project.Run("vfx.preview", { { "entities", { UUIDToJson(entity) } }, { "action", "seek" }, { "time", 3.0 } });
		const ParticleWorld* world = ParticleWorld::Find(*project.Context.GetEditScene());
		REQUIRE(world);
		const uint32_t seekRing = world->GetRecordedSteps();
		const uint32_t ring = ParticleWorldSettings().RecordedSteps;
		REQUIRE(seekRing > ring + 4);
		const uint64_t seekEnd = world->GetLatestStep();
		const uint64_t evicted = world->GetEvictedThrough();
		REQUIRE(world->FindStep(seekEnd - seekRing + 1));

		project.Run("vfx.preview", { { "action", "play" } });
		project.UpdateUntil([&]() { return world->GetLatestStep() >= seekEnd + 2; });
		const uint64_t played = world->GetLatestStep() - seekEnd;
		// Each played step pushed out one record, the oldest; the rest of the seek's are still there.
		CHECK(world->GetRecordedSteps() == seekRing);
		CHECK(world->FindStep(seekEnd - seekRing + 1 + played));
		CHECK(world->FindStep(seekEnd));
		CHECK(world->GetEvictedThrough() == std::max(evicted, seekEnd - seekRing + played));

		// Once every record is a played step, the ring has its size again.
		project.UpdateUntil([&]() { return world->GetLatestStep() >= seekEnd + seekRing + 1; });
		CHECK(world->GetRecordedSteps() < seekRing);
		CHECK(world->FindStep(world->GetLatestStep()));
	}

	TEST_CASE("vfx.preview plays every effect with all, refuses what it cannot do, and vfx.stats counts the instances")
	{
		VFXProject project("VFXPreviewAll");
		project.CreateEffectEntity(project.Fire);
		project.CreateEffectEntity(project.Fire, glm::vec3(4.0f, 0.0f, 0.0f));
		const UUID plain = *UUIDFromJson(project.Run("entity.create", { { "name", "Plain" } })["id"]);
		const nlohmann::json all = project.Run("vfx.preview", { { "all", true } });
		CHECK(all["all"] == true);
		CHECK(all["effects"].size() == 2);
		const nlohmann::json stats = project.Run("vfx.stats");
		CHECK(stats["mode"] == "edit");
		CHECK(stats["instances"] == 2);
		CHECK(stats["effects"].size() == 2);
		CHECK(project.Run("vfx.preview", { { "all", false } })["effects"].empty());

		const nlohmann::json requests[] = {
			{ { "action", "jump" } },
			{ { "action", "seek" } },
			{ { "action", "seek" }, { "time", -1 } },
			{ { "action", "seek" }, { "time", 600 } },
			{ { "action", "play" }, { "time", 1 } },
			{ { "speed", "fast" } },
			{ { "speed", 1000 } },
			{ { "speed", 1e300 } },
			{ { "action", "seek" }, { "time", 1e300 } },
			{ { "entities", { UUIDToJson(plain) } } },
			{ { "entities", { "123" } } },
		};
		for (const nlohmann::json& request : requests)
		{
			INFO(request.dump());
			CHECK(project.Try("vfx.preview", request).ErrorKind == EditorCommandError::InvalidParameters);
		}
		// Nothing to seek: no effect is previewed.
		CHECK(project.Try("vfx.preview", { { "action", "seek" }, { "time", 1 } }).ErrorKind == EditorCommandError::Failed);
	}

	TEST_CASE("A seek of many effects runs a budget of steps per frame and keeps a bounded ring of records")
	{
		VFXProject project("VFXPreviewSeekBudget");
		constexpr int c_Effects = 8;
		nlohmann::json entities = nlohmann::json::array();
		for (int i = 0; i < c_Effects; ++i)
			entities.push_back(UUIDToJson(project.CreateEffectEntity(project.Fire, glm::vec3(static_cast<float>(i) * 3.0f, 0.0f, 0.0f))));
		project.Run("vfx.preview", { { "entities", entities } });
		VFXPreview* preview = project.Context.FindVFXPreview();
		REQUIRE(preview);
		project.UpdateUntil([&]() { return preview->GetStatus().size() == c_Effects && preview->GetStatus()[0].Loaded; });

		// 30 seconds are 1800 fixed steps of eight effects: more than a frame's budget, so the command answers frames later and
		// the editor keeps drawing meanwhile.
		const auto runSeek = [&](const std::function<void()>& whileSeeking)
		{
			EditorCommandResult seek = project.Commands.Execute(project.Context, "vfx.preview", { { "action", "seek" }, { "time", 30.0 } });
			int frames = 0;
			bool sawSeeking = false;
			while (seek.IsPending() && frames < 1000)
			{
				project.Context.Update(Timestep(1.0f / 60.0f));
				const bool done = PollCommandResult(seek, project.Context);
				frames++;
				if (!done && preview->IsSeeking() && !sawSeeking)
				{
					sawSeeking = true;
					CHECK(preview->IsAnimating());
					if (whileSeeking)
						whileSeeking();
				}
			}
			REQUIRE_FALSE(seek.IsPending());
			CHECK(sawSeeking);
			if (!whileSeeking)
				CHECK(frames > 2);
			return seek;
		};
		const EditorCommandResult seeked = runSeek({});
		REQUIRE(seeked.Success);
		const nlohmann::json first = seeked.Value;
		CHECK_FALSE(preview->IsSeeking());
		CHECK(first["state"] == "Paused");
		REQUIRE(first["effects"].size() == c_Effects);
		CHECK(first["effects"][0]["time"].get<double>() == doctest::Approx(30.0).epsilon(0.01));
		// The ring keeps no more than the particles' lifetimes reach, within its bounds.
		const ParticleWorld* world = ParticleWorld::Find(*project.Context.GetEditScene());
		REQUIRE(world);
		CHECK(world->GetRecordedSteps() <= VFXPreview::c_MaxSeekRecordedSteps);
		CHECK(world->GetRecordedSteps() < 1800);
		// The same counts every time.
		CHECK(project.Run("vfx.preview", { { "action", "seek" }, { "time", 30.0 } })["effects"] == first["effects"]);

		// What changes the preview while a seek runs ends it with the reason.
		const EditorCommandResult ended = runSeek([&]() { project.Run("vfx.preview", { { "action", "pause" } }); });
		CHECK_FALSE(ended.Success);
		CHECK(ended.Error.find("ause") != std::string::npos);
		CHECK_FALSE(preview->IsSeeking());
	}

	TEST_CASE("The preview follows its entities without changing the scene: moves, deactivation and another effect")
	{
		VFXProject project("VFXPreviewFollow");
		const AssetHandle smoke = *UUIDFromJson(project.Run("vfx.create", { { "path", "Effects/Smoke" }, { "preset", "Smoke" } })["asset"]);
		const UUID id = project.CreateEffectEntity(project.Fire);
		project.FinishSaves();
		project.Run("scene.saveAs", { { "path", "Scenes/Follow.stscene" } });
		project.FinishSaves();
		const std::filesystem::path sceneFile = project.Context.GetAssetManager()->GetAssetDirectory() / "Scenes" / "Follow.stscene";
		const std::string saved = project.ReadFile(sceneFile);
		REQUIRE_FALSE(project.Context.IsSceneModified());
		const uint64_t undoVersion = project.Context.GetUndoStack().GetVersion();
		const size_t steps = project.Context.GetUndoStack().GetCount();

		VFXPreview* preview = project.Context.FindVFXPreview();
		REQUIRE(preview);
		project.Run("vfx.preview", { { "entities", { UUIDToJson(id) } }, { "action", "seek" }, { "time", 2.0 } });
		project.Run("vfx.preview", { { "action", "play" } });
		for (int frame = 0; frame < 20; frame++)
			project.Context.Update(Timestep(1.0f / 60.0f));
		ParticleWorld* world = ParticleWorld::Find(*project.Context.GetEditScene());
		REQUIRE(world);
		REQUIRE(preview->FindInstance(id) != 0);
		// Playing and seeking recorded nothing.
		CHECK(project.Context.GetUndoStack().GetCount() == steps);
		CHECK(project.Context.GetUndoStack().GetVersion() == undoVersion);
		CHECK_FALSE(project.Context.IsSceneModified());

		// Deactivated, its effect holds (no particles are born, none are drawn); active again, it plays on.
		project.Run("entity.setActive", { { "entities", { UUIDToJson(id) } }, { "active", false } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(world->IsHeld(preview->FindInstance(id)));
		project.Run("entity.setActive", { { "entities", { UUIDToJson(id) } }, { "active", true } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK_FALSE(world->IsHeld(preview->FindInstance(id)));

		// Those were edits (their own steps); undoing them leaves the scene as saved: the preview itself changed nothing.
		project.Run("edit.undo");
		project.Run("edit.undo");
		CHECK_FALSE(project.Context.IsSceneModified());
		project.Run("scene.save");
		CHECK(project.ReadFile(sceneFile) == saved);

		// Another effect on the entity (set directly, as the Inspector's Effect row would): the preview plays that one.
		Entity entity = project.Context.GetEditScene()->GetEntityByUUID(id);
		entity.GetComponent<ParticleSystemComponent>().Effect = smoke;
		entity.MarkModified<ParticleSystemComponent>();
		project.UpdateUntil([&]()
		{
			const ParticleInstanceSettings* settings = world->GetInstanceSettings(preview->FindInstance(id));
			return settings && settings->Effect == smoke;
		});
		project.Run("vfx.preview", { { "action", "stop" }, { "entities", nlohmann::json::array() } });
	}

	TEST_CASE("The preview stops while the game plays: vfx.preview refuses and vfx.stats counts the game's effects")
	{
		VFXProject project("VFXPreviewPlay");
		const UUID id = project.CreateEffectEntity(project.Fire);
		project.Run("vfx.preview", { { "entities", { UUIDToJson(id) } } });
		VFXPreview* preview = project.Context.FindVFXPreview();
		REQUIRE(preview);
		project.UpdateUntil([&]() { return preview->GetPreviewedCount() == 1; });

		project.Run("play.start");
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(project.Try("vfx.preview", { { "action", "play" } }).ErrorKind == EditorCommandError::Failed);
		CHECK(project.Run("vfx.stats")["mode"] == "play");
		project.Run("play.stop");
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(project.Run("vfx.stats")["mode"] == "edit");
		// The pinned entity plays again in the edited scene.
		project.UpdateUntil([&]() { return preview->GetPreviewedCount() == 1 && preview->FindInstance(id) != 0; });
	}

	TEST_CASE("The selected effects' emitter shapes and bounds are drawn once their asset is loaded")
	{
		VFXProject project("VFXGizmos");
		const UUID id = project.CreateEffectEntity(project.Fire, glm::vec3(2.0f, 0.0f, 0.0f));
		Scene& scene = *project.Context.GetEditScene();
		const Entity entity = scene.GetEntityByUUID(id);
		project.Loaded(project.Fire);
		scene.UpdateWorldTransforms();

		DebugDraw shapes;
		VFXPreview::DrawGizmos(shapes, scene, std::span<const Entity>(&entity, 1), false);
		CHECK(shapes.GetLineCount() > 0);
		// Every line is near the entity: the shapes are placed by its transform.
		for (const DebugLineVertex& vertex : shapes.GetLines(DebugDrawDepth::Tested))
			CHECK(glm::length(vertex.Position - glm::vec3(2.0f, 1.0f, 0.0f)) < 3.0f);
		DebugDraw withBounds;
		VFXPreview::DrawGizmos(withBounds, scene, std::span<const Entity>(&entity, 1), true);
		CHECK(withBounds.GetLineCount() == shapes.GetLineCount() + 12);

		// An entity without an effect draws nothing.
		const Entity plain = scene.GetEntityByUUID(*UUIDFromJson(project.Run("entity.create", { { "name", "Plain" } })["id"]));
		DebugDraw none;
		VFXPreview::DrawGizmos(none, scene, std::span<const Entity>(&plain, 1), true);
		CHECK(none.IsEmpty());

		// A selected group larger than the scene's effects (which are searched in it then) draws the effects it holds, and only
		// those.
		std::vector<Entity> group = { plain };
		for (int index = 0; index < 8; index++)
			group.push_back(scene.CreateEntity("Member"));
		const auto byHandle = [](const Entity& a, const Entity& b) { return a.GetHandle() < b.GetHandle(); };
		std::sort(group.begin(), group.end(), byHandle);
		DebugDraw without;
		VFXPreview::DrawGizmos(without, scene, group, true);
		CHECK(without.IsEmpty());
		group.insert(std::upper_bound(group.begin(), group.end(), entity, byHandle), entity);
		DebugDraw with;
		VFXPreview::DrawGizmos(with, scene, group, true);
		CHECK(with.GetLineCount() == withBounds.GetLineCount());
	}
}

TEST_SUITE("Editor.VFX.Placement")
{
	TEST_CASE("asset.place puts an effect's origin on the point, with a Particle System playing it")
	{
		VFXProject project("VFXPlace");
		const nlohmann::json placed = project.Run("asset.place", { { "asset", "Effects/Fire.stparticles" }, { "point", { 1, 2, 3 } } });
		CHECK(placed["placedOn"] == "point");
		CHECK(placed["translation"] == nlohmann::json { 1.0, 2.0, 3.0 });
		// The bounds are the effect's, around where it went.
		CHECK(placed["bounds"]["min"][1].get<double>() == doctest::Approx(2.0 - 0.2));
		const Entity entity = project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(placed["id"]));
		REQUIRE(entity);
		REQUIRE(entity.HasComponent<ParticleSystemComponent>());
		CHECK(entity.GetComponent<ParticleSystemComponent>().Effect == project.Fire);
		CHECK(entity.GetName() == "Fire");
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Place 'Fire'");
		project.Run("edit.undo");
		CHECK_FALSE(project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(placed["id"])));
	}

	TEST_CASE("The ghost of a dragged effect shows its bounds around the point its origin goes to")
	{
		VFXProject project("VFXGhost");
		PlacementPreview preview;
		PlacementPointer pointer;
		pointer.Asset = project.Fire;
		pointer.MaxDistance = 1000.0f;
		pointer.FallbackDistance = 10.0f;
		pointer.PointerRay = Ray(glm::vec3(3.0f, 10.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		// While it loads its box is unknown (a marker shows); once loaded the box is the effect's bounds over the grid point.
		project.UpdateUntil([&]()
		{
			preview.Update(project.Context, pointer);
			return preview.GetPlacement() && preview.GetPlacement()->PlacedBounds.IsValid();
		});
		CHECK(preview.GetKind() == PlacementPreview::Kind::Place);
		const EditorPlacement::Placement& placement = *preview.GetPlacement();
		CHECK(placement.Source == EditorPlacement::PlacementSource::Grid);
		CHECK(placement.Translation.x == doctest::Approx(3.0f));
		CHECK(placement.Translation.y == doctest::Approx(0.0f));
		// The Fire preset's bounds (its values are tuned in Presets/VFX), raised by the grid point's height of 0.
		const ParticleSystemData& fire = project.Loaded(project.Fire)->GetData();
		CHECK(placement.PlacedBounds.Min.y == doctest::Approx(fire.BoundsCenter.y - fire.BoundsExtents.y));
		CHECK(placement.PlacedBounds.Max.y == doctest::Approx(fire.BoundsCenter.y + fire.BoundsExtents.y));
	}

	TEST_CASE("Two vfx.addPreset calls in one frame share the asset the first one writes")
	{
		VFXProject project("VFXAddPresetTwice");
		EditorCommandResult first = project.Commands.Execute(project.Context, "vfx.addPreset", { { "preset", "Dust" } });
		EditorCommandResult second = project.Commands.Execute(project.Context, "vfx.addPreset", { { "preset", "Dust" }, { "translation", { 2, 0, 0 } } });
		REQUIRE(first.IsPending());
		REQUIRE(second.IsPending());
		const EditorCommandResult made = CompleteCommand(project.Context, std::move(first));
		const EditorCommandResult shared = CompleteCommand(project.Context, std::move(second));
		REQUIRE(made.Success);
		REQUIRE(shared.Success);
		CHECK(made.Value["created"] == true);
		CHECK(shared.Value["created"] == false);
		CHECK(shared.Value["asset"] == made.Value["asset"]);
		CHECK(shared.Value["path"] == "Effects/Dust.stparticles");
		project.FinishSaves();
		CHECK_FALSE(std::filesystem::exists(project.Context.GetAssetManager()->GetAssetDirectory() / "Effects" / "Dust 2.stparticles"));
	}

	TEST_CASE("Refused creates leave no file and no undo step")
	{
		VFXProject project("VFXCreateRefused");
		const size_t steps = project.Context.GetUndoStack().GetCount();
		const nlohmann::json refused[] = {
			{ { "path", "Effects/Bad" }, { "preset", "Rain" } },
			{ { "path", "Effects/Bad.png" } },
			{ { "path", "Effects/Bad" }, { "preset", "Fire" }, { "content", nlohmann::json::object() } },
			{ { "path", "Effects/Bad" }, { "content", { { "Emitters", "none" } } } },
		};
		for (const nlohmann::json& request : refused)
		{
			INFO(request.dump());
			CHECK(project.Try("vfx.create", request).ErrorKind == EditorCommandError::InvalidParameters);
		}
		// A file that is there is never written over.
		CHECK_FALSE(project.Try("vfx.create", { { "path", "Effects/Fire" } }).Success);
		project.FinishSaves();
		CHECK(project.Context.GetUndoStack().GetCount() == steps);
		const std::filesystem::path effects = project.Context.GetAssetManager()->GetAssetDirectory() / "Effects";
		CHECK_FALSE(std::filesystem::exists(effects / "Bad.stparticles"));
		CHECK_FALSE(std::filesystem::exists(effects / "Bad.png"));

		// Content given instead of a preset is what the file holds.
		const nlohmann::json content = project.Run("vfx.get", { { "asset", UUIDToJson(project.Fire) } })["content"];
		const nlohmann::json copy = project.Run("vfx.create", { { "path", "Effects/Copy" }, { "content", content } });
		CHECK(copy["warnings"].empty());
		CHECK(project.Run("vfx.get", { { "asset", copy["asset"] } })["content"] == content);
	}

	TEST_CASE("Members of an effect this engine does not know are reported, and a saved edit says it drops them")
	{
		VFXProject project("VFXUnknownMembers");
		nlohmann::json document = nlohmann::json::parse(project.ReadFile(project.FireFile));
		document["ParticleSystem"]["FutureSetting"] = 3;
		document["ParticleSystem"]["Emitters"][0]["FutureEmitterSetting"] = true;
		REQUIRE(FileSystem::WriteText(project.FireFile, document.dump(1, '\t')));

		const nlohmann::json described = project.Run("vfx.get", { { "asset", UUIDToJson(project.Fire) } });
		const std::string warnings = described["warnings"].dump();
		CHECK(warnings.find("FutureSetting") != std::string::npos);
		CHECK(warnings.find("FutureEmitterSetting") != std::string::npos);
		const nlohmann::json edited = project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "properties", { { "Seed", 9 } } } });
		CHECK(edited["warnings"].dump().find("Not kept by a saved edit") != std::string::npos);
		const nlohmann::json saved = nlohmann::json::parse(project.ReadFile(project.FireFile));
		CHECK_FALSE(saved["ParticleSystem"].contains("FutureSetting"));
		CHECK(saved["ParticleSystem"]["Seed"] == 9);
	}

	TEST_CASE("component.add and component.remove take a Particle System in one undo step each, and while playing make and end its effect")
	{
		VFXProject project("VFXComponentCommands");
		const UUID id = *UUIDFromJson(project.Run("entity.create", { { "name", "Torch" } })["id"]);
		const size_t steps = project.Context.GetUndoStack().GetCount();
		project.Run("component.add", { { "entity", UUIDToJson(id) }, { "component", "ParticleSystem" }, { "values", { { "Effect", UUIDToJson(project.Fire) } } } });
		CHECK(project.Context.GetUndoStack().GetCount() == steps + 1);
		const auto effectOf = [&]() -> std::optional<AssetHandle>
		{
			const Entity entity = project.Context.GetEditScene()->GetEntityByUUID(id);
			REQUIRE(entity);
			if (!entity.HasComponent<ParticleSystemComponent>())
				return std::nullopt;
			return entity.GetComponent<ParticleSystemComponent>().Effect;
		};
		CHECK(effectOf() == std::optional<AssetHandle>(project.Fire));
		project.Run("edit.undo");
		CHECK_FALSE(effectOf().has_value());
		project.Run("edit.redo");
		CHECK(effectOf() == std::optional<AssetHandle>(project.Fire));
		const nlohmann::json described = project.Run("entity.get", { { "entity", UUIDToJson(id) } });
		CHECK(described.dump().find("ParticleSystem") != std::string::npos);

		// While playing, adding it to the running copy makes an instance of its effect, and removing it ends that one.
		const UUID other = *UUIDFromJson(project.Run("entity.create", { { "name", "Lantern" } })["id"]);
		project.Run("play.start");
		project.Context.Update(Timestep(1.0f / 60.0f));
		const Ref<Scene>& running = project.Context.GetActiveScene();
		EffectsSystem* effects = running->GetSystem<EffectsSystem>();
		REQUIRE(effects);
		CHECK(effects->GetWorld().GetInstanceCount() == 1);
		project.Run("component.add", { { "entity", UUIDToJson(other) }, { "component", "ParticleSystem" }, { "values", { { "Effect", UUIDToJson(project.Fire) } } } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		const Entity lantern = running->GetEntityByUUID(other);
		REQUIRE(lantern);
		CHECK(effects->FindInstance(lantern) != 0);
		CHECK(effects->GetWorld().GetInstanceCount() == 2);
		project.Run("component.remove", { { "entity", UUIDToJson(other) }, { "component", "ParticleSystem" } });
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(effects->FindInstance(lantern) == 0);
		CHECK(effects->GetWorld().GetInstanceCount() == 1);
		project.Run("play.stop");
		// The running copy's changes stay there.
		project.Context.Update(Timestep(1.0f / 60.0f));
		CHECK_FALSE(project.Context.GetEditScene()->GetEntityByUUID(other).HasComponent<ParticleSystemComponent>());
	}

	TEST_CASE("vfx.addPreset makes the preset's asset the first time and reuses it afterwards")
	{
		VFXProject project("VFXAddPreset");
		const nlohmann::json first = project.Run("vfx.addPreset", { { "preset", "sparks" }, { "translation", { 0, 1, 0 } } });
		CHECK(first["created"] == true);
		CHECK(first["path"] == "Effects/Sparks.stparticles");
		const AssetHandle sparks = *UUIDFromJson(first["asset"]);
		const Entity made = project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(first["id"]));
		REQUIRE(made);
		CHECK(made.GetComponent<ParticleSystemComponent>().Effect == sparks);
		CHECK(made.GetComponent<TransformComponent>().Translation == glm::vec3(0.0f, 1.0f, 0.0f));
		CHECK(made.GetName() == "Sparks");
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Add Sparks");
		// The sparks bounce on a plane through the effect's origin (the surface placement puts it on), not at the world's
		// height 0.
		const nlohmann::json sparksContent = project.Run("vfx.get", { { "asset", first["asset"] } })["content"];
		CHECK(FindModule(sparksContent, 0, "Collision")["Planes"][0]["Space"] == "Local");

		// Unchanged: the same asset again.
		const nlohmann::json again = project.Run("vfx.addPreset", { { "preset", "Sparks" } });
		CHECK(again["created"] == false);
		CHECK(*UUIDFromJson(again["asset"]) == sparks);

		// Changed since: a fresh copy of the preset, so the menu always gives what the preset looks like; the changed one is
		// never overwritten.
		project.Run("vfx.set", { { "asset", UUIDToJson(sparks) }, { "emitter", "Sparks" }, { "module", "Spawn" }, { "properties", { { "Rate", 5 } } } });
		const std::string changed = project.ReadFile(project.Context.GetAssetManager()->GetAbsolutePath(sparks));
		const nlohmann::json second = project.Run("vfx.addPreset", { { "preset", "Sparks" }, { "parent", first["id"] } });
		CHECK(second["created"] == true);
		CHECK(second["path"] == "Effects/Sparks 2.stparticles");
		const AssetHandle fresh = *UUIDFromJson(second["asset"]);
		CHECK(fresh != sparks);
		CHECK(project.ReadFile(project.Context.GetAssetManager()->GetAbsolutePath(sparks)) == changed);
		const nlohmann::json sparksPreset = *ParticleSystemEdit::MakePresetContent(project.Context.GetPresetsDirectory(), "Sparks");
		CHECK(ParticleSystemEdit::MatchesPresetContent(project.Context, fresh, sparksPreset));
		CHECK_FALSE(ParticleSystemEdit::MatchesPresetContent(project.Context, sparks, sparksPreset));
		CHECK_FALSE(first.contains("light"));
		const Entity child = project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(second["id"]));
		REQUIRE(child);
		CHECK(child.GetParent() == made);
		CHECK(child.GetComponent<ParticleSystemComponent>().Effect == fresh);

		// One undo step takes the entity and the fresh asset back (to the trash); redo returns both.
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Add Sparks");
		const std::filesystem::path freshFile = project.Context.GetAssetManager()->GetAbsolutePath(fresh);
		project.Run("edit.undo");
		project.FinishSaves();
		CHECK_FALSE(project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(second["id"])));
		CHECK_FALSE(std::filesystem::exists(freshFile));
		project.Run("edit.redo");
		project.FinishSaves();
		CHECK(std::filesystem::exists(freshFile));
		const Entity redone = project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(second["id"]));
		REQUIRE(redone);
		CHECK(redone.GetComponent<ParticleSystemComponent>().Effect == fresh);

		CHECK(project.Try("vfx.addPreset", { { "preset", "Rain" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Try("vfx.addPreset", { { "preset", "Fire" }, { "translation", { 0, "up", 0 } } }).ErrorKind == EditorCommandError::InvalidParameters);
	}
}
