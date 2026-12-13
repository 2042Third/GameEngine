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
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/ParticleWorld.h>
#include <Strata/VFX/VFXComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/VFX/ParticleSystemAsset.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr std::chrono::minutes c_SaveTimeout { 5 };

	// An editor with a project holding the Fire preset as "Effects/Fire.stparticles".
	struct VFXProject
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Directory;
		AssetHandle Fire = UUID::Null();
		std::filesystem::path FireFile;

		explicit VFXProject(const std::string& name)
			: Directory(CreateTemporaryDirectory(name) / "Game")
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(Directory) }, { "name", "Game" } });
			const nlohmann::json created = Run("vfx.create", { { "path", "Effects/Fire" }, { "preset", "Fire" } });
			Fire = *UUIDFromJson(created["asset"]);
			FireFile = Context.GetAssetManager()->GetAbsolutePath(Fire);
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
	TEST_CASE("Every preset bakes without warnings and differs from the others")
	{
		std::vector<std::string> documents;
		for (const std::string_view preset : ParticleSystemEdit::GetPresetNames())
		{
			INFO(std::string(preset));
			const std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(preset);
			REQUIRE(content.has_value());
			std::string error;
			std::vector<std::string> warnings;
			const std::optional<std::string> document = ParticleSystemEdit::BuildDocument(*content, &error, &warnings);
			INFO(error);
			REQUIRE(document.has_value());
			CHECK(warnings.empty());
			CHECK(std::find(documents.begin(), documents.end(), *document) == documents.end());
			documents.push_back(*document);
		}
		CHECK(ParticleSystemEdit::MakePresetContent("fire").has_value());
		CHECK_FALSE(ParticleSystemEdit::MakePresetContent("Rain").has_value());
	}

	TEST_CASE("vfx.create writes the preset's document in the background, never over a file, and undo trashes it")
	{
		VFXProject project("VFXCreate");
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
		CHECK(project.ReadFile(project.FireFile).find("\"Rate\": 40") != std::string::npos);
		CHECK(std::get<ParticleValue>(project.Loaded(project.Fire)->GetData().Emitters[0].FindModule("Spawn")->Fields[0]).Min == doctest::Approx(40.0f));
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
		const nlohmann::json previewed = project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "emitter", "Flames" }, { "module", "Renderer" },
			{ "properties", { { "Emission", 20000 } } }, { "save", false } });
		CHECK(previewed["saved"] == false);
		CHECK(project.Loaded(project.Fire)->GetEmitterParams()[0].Renderer.Emission == doctest::Approx(20000.0f));
		CHECK(project.ReadFile(project.FireFile) == before);
		CHECK(project.Context.GetUndoStack().GetCount() == steps);
		CHECK(project.Run("vfx.get", { { "asset", UUIDToJson(project.Fire) } })["saved"] == false);

		// Saving the value the file holds puts the loaded effect back: saved again, no step.
		const nlohmann::json restored = project.Run("vfx.set", { { "asset", UUIDToJson(project.Fire) }, { "emitter", "Flames" }, { "module", "Renderer" },
			{ "properties", { { "Emission", 15000 } } } });
		CHECK(restored["saved"] == true);
		CHECK(project.Loaded(project.Fire)->GetEmitterParams()[0].Renderer.Emission == doctest::Approx(15000.0f));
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
		const std::optional<nlohmann::json> preset = ParticleSystemEdit::MakePresetContent("Fire");
		while (project.Context.GetUndoStack().GetUndoName() != "Create Effects/Fire.stparticles")
			project.Run("edit.undo");
		const std::optional<nlohmann::json> written = JsonUtils::Parse(project.ReadFile(project.FireFile));
		REQUIRE(written.has_value());
		CHECK(*ParticleSystemEdit::BuildDocument(*preset) == JsonUtils::Dump(*written, 1, '\t') + "\n");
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
	TEST_CASE("Selected effects play in the edited scene without changing it, and stop playing when deselected")
	{
		VFXProject project("VFXPreviewSelection");
		const UUID entity = project.CreateEffectEntity(project.Fire);
		const UUID other = project.CreateEffectEntity(project.Fire, glm::vec3(5.0f, 0.0f, 0.0f));
		const size_t steps = project.Context.GetUndoStack().GetCount();
		const uint64_t undoVersion = project.Context.GetUndoStack().GetVersion();
		VFXPreview* preview = project.Context.FindVFXPreview();
		REQUIRE(preview);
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
		CHECK(placement.PlacedBounds.Min.y == doctest::Approx(-0.2f));
		CHECK(placement.PlacedBounds.Max.y == doctest::Approx(3.0f));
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

		// Changed since: still reused, never overwritten.
		project.Run("vfx.set", { { "asset", UUIDToJson(sparks) }, { "emitter", "Sparks" }, { "module", "Spawn" }, { "properties", { { "Rate", 5 } } } });
		const std::string changed = project.ReadFile(project.Context.GetAssetManager()->GetAbsolutePath(sparks));
		const nlohmann::json second = project.Run("vfx.addPreset", { { "preset", "Sparks" }, { "parent", first["id"] } });
		CHECK(second["created"] == false);
		CHECK(*UUIDFromJson(second["asset"]) == sparks);
		CHECK(project.ReadFile(project.Context.GetAssetManager()->GetAbsolutePath(sparks)) == changed);
		const Entity child = project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(second["id"]));
		REQUIRE(child);
		CHECK(child.GetParent() == made);

		CHECK(project.Try("vfx.addPreset", { { "preset", "Rain" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Try("vfx.addPreset", { { "preset", "Fire" }, { "translation", { 0, "up", 0 } } }).ErrorKind == EditorCommandError::InvalidParameters);
	}
}
