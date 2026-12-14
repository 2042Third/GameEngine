#include "Editor/CommandUtils.h"

#include "Editor/DocumentSaver.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorPreferences.h"
#include "Editor/SceneEdit.h"
#include "Editor/SettingsFileWriter.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/AssetRegistration.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Base64.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Math/Math.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Scene/ComponentAccess.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>
#include <Strata/World/WorldStreamingSystem.h>

#include <algorithm>
#include <cmath>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace Strata
{

	namespace CommandUtils
	{

		nlohmann::json ObjectSchema(std::initializer_list<std::pair<const char*, nlohmann::json>> properties, std::vector<std::string> required)
		{
			nlohmann::json schema = { { "type", "object" }, { "properties", nlohmann::json::object() }, { "additionalProperties", false } };
			for (const auto& [name, property] : properties)
				schema["properties"][name] = property;
			if (!required.empty())
				schema["required"] = required;
			return schema;
		}

		nlohmann::json StringSchema(std::string description)
		{
			return { { "type", "string" }, { "description", std::move(description) } };
		}

		nlohmann::json BoolSchema(std::string description)
		{
			return { { "type", "boolean" }, { "description", std::move(description) } };
		}

		nlohmann::json IntegerSchema(std::string description, int64_t minimum, int64_t maximum)
		{
			return { { "type", "integer" }, { "description", std::move(description) }, { "minimum", minimum }, { "maximum", maximum } };
		}

		nlohmann::json NumberSchema(std::string description)
		{
			return { { "type", "number" }, { "description", std::move(description) } };
		}

		nlohmann::json NumberRangeSchema(std::string description, double minimum, double maximum)
		{
			return { { "type", "number" }, { "description", std::move(description) }, { "minimum", minimum }, { "maximum", maximum } };
		}

		nlohmann::json Vec3Schema(std::string description)
		{
			return { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 }, { "description", std::move(description) } };
		}

		nlohmann::json EntitySchema(std::string description)
		{
			return { { "type", "string" }, { "pattern", "^[0-9A-Fa-f]{1,16}$" }, { "description", std::move(description) + " (entity ID)" } };
		}

		nlohmann::json OptionalEntitySchema(std::string description)
		{
			return { { "type", { "string", "null" } }, { "description", std::move(description) + " (entity ID or null)" } };
		}

		nlohmann::json EntityArraySchema(std::string description)
		{
			return { { "type", "array" }, { "items", { { "type", "string" } } }, { "minItems", 1 }, { "description", std::move(description) + " (entity IDs)" } };
		}

		nlohmann::json AssetSchema(std::string description)
		{
			return { { "type", "string" }, { "description", std::move(description) + " (asset handle, or path relative to the asset directory)" } };
		}

		nlohmann::json AnyObjectSchema(std::string description)
		{
			return { { "type", "object" }, { "description", std::move(description) } };
		}

		std::optional<FoundAsset> FindAsset(std::string_view reference)
		{
			const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
			// A handle first; text that only looks like one (a file named "beef") falls through to the path lookup.
			if (std::optional<UUID> parsed = UUID::FromString(reference); parsed && parsed->IsValid())
			{
				if (manager && manager->IsHandleValid(*parsed))
					return FoundAsset { *parsed, manager->GetAssetType(*parsed) };
				for (const BuiltinAssetInfo& builtin : BuiltinAssets::GetAll())
				{
					if (builtin.Handle == *parsed)
						return FoundAsset { builtin.Handle, builtin.Type };
				}
			}
			if (manager)
			{
				const AssetHandle handle = manager->FindAssetByPath(reference);
				if (handle.IsValid())
					return FoundAsset { handle, manager->GetAssetType(handle) };
			}
			for (const BuiltinAssetInfo& builtin : BuiltinAssets::GetAll())
			{
				if (reference == fmt::format("Builtin/{}", builtin.Name))
					return FoundAsset { builtin.Handle, builtin.Type };
			}
			return std::nullopt;
		}

		AssetHandle ResolveAsset(EditorContext&, CommandArguments& arguments, std::string_view name, AssetType expectedType)
		{
			const std::string reference = arguments.GetString(name);
			if (!arguments.IsValid())
				return UUID::Null();

			const std::optional<FoundAsset> asset = FindAsset(reference);
			if (!asset)
			{
				arguments.SetError(fmt::format("Parameter '{}': no asset '{}'", name, reference));
				return UUID::Null();
			}
			if (expectedType != AssetType::None && asset->Type != expectedType)
			{
				arguments.SetError(fmt::format("Parameter '{}': '{}' is a {}, not a {}", name, reference, AssetTypeToString(asset->Type), AssetTypeToString(expectedType)));
				return UUID::Null();
			}
			return asset->Handle;
		}

		nlohmann::json DescribeEntity(Entity entity)
		{
			Entity parent = entity.GetParent();
			nlohmann::json children = nlohmann::json::array();
			for (Entity child : entity.GetChildren())
				children.push_back(UUIDToJson(child.GetUUID()));
			return {
				{ "id", UUIDToJson(entity.GetUUID()) },
				{ "name", entity.GetName() },
				{ "parent", parent ? UUIDToJson(parent.GetUUID()) : nlohmann::json(nullptr) },
				{ "active", entity.IsActive() },
				{ "children", std::move(children) },
				{ "components", ComponentAccess::SerializeEntityComponents(entity) }
			};
		}

		nlohmann::json DescribeWorldTransform(const glm::mat4& world, const std::optional<glm::vec3>& angles)
		{
			glm::vec3 position(0.0f);
			glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 scale(1.0f);
			Math::DecomposeTransform(world, position, rotation, scale);
			const glm::vec3 euler = angles && RotationHints::Matches(*angles, rotation) ? *angles : Math::QuatToEulerDegrees(rotation);
			return {
				{ "position", { position.x, position.y, position.z } },
				{ "rotation", { { "euler", { euler.x, euler.y, euler.z } }, { "quaternion", { rotation.x, rotation.y, rotation.z, rotation.w } } } },
				{ "scale", { scale.x, scale.y, scale.z } } };
		}

		nlohmann::json DescribeWorldTransform(const EditorContext& context, Entity entity)
		{
			Scene& scene = *entity.GetScene();
			const TransformComponent& transform = entity.GetComponent<TransformComponent>();
			const ComponentInfo* info = ComponentRegistry::Find<TransformComponent>();
			const std::optional<glm::vec3> angles = info ? context.GetRotationHints().Find(entity.GetUUID(), info->Name, "Rotation", transform.Rotation)
				: std::nullopt;
			return DescribeWorldTransform(scene.GetWorldTransform(entity), angles);
		}

		nlohmann::json DescribeBounds(const AABB& bounds, bool pending)
		{
			if (!bounds.IsValid())
				return nullptr;
			const glm::vec3 size = bounds.Max - bounds.Min;
			const glm::vec3 center = bounds.GetCenter();
			return {
				{ "min", { bounds.Min.x, bounds.Min.y, bounds.Min.z } },
				{ "max", { bounds.Max.x, bounds.Max.y, bounds.Max.z } },
				{ "size", { size.x, size.y, size.z } },
				{ "center", { center.x, center.y, center.z } },
				{ "pending", pending } };
		}

		std::optional<glm::vec3> ReadVec3(const nlohmann::json& value)
		{
			if (!value.is_array() || value.size() != 3)
				return std::nullopt;
			glm::vec3 result(0.0f);
			for (int axis = 0; axis < 3; axis++)
			{
				if (!value[axis].is_number())
					return std::nullopt;
				result[axis] = value[axis].get<float>();
				if (!std::isfinite(result[axis]))
					return std::nullopt;
			}
			return result;
		}

		nlohmann::json DescribeProject(const EditorContext& context)
		{
			const Ref<Project>& project = context.GetProject();
			if (!project)
				return { { "open", false } };
			const ProjectConfig& config = project->GetConfig();
			return {
				{ "open", true },
				{ "name", config.Name },
				{ "path", FileSystem::ToUTF8(project->GetProjectFile()) },
				{ "directory", FileSystem::ToUTF8(project->GetProjectDirectory()) },
				{ "assetDirectory", FileSystem::ToUTF8(project->GetAssetDirectory()) },
				{ "startScene", config.StartScene.IsValid() ? UUIDToJson(config.StartScene) : nlohmann::json(nullptr) },
				{ "export", { { "alwaysInclude", config.Export.AlwaysInclude } } },
				{ "game", DescribeGameInfo(config.Game) },
				{ "fileState", SettingsFileStateToString(context.GetProjectFileState()) },
				{ "fileError", context.HasUnwrittenProjectSettings() ? nlohmann::json(context.GetProjectFileError()) : nlohmann::json(nullptr) } };
		}

		nlohmann::json DescribeGameInfo(const ProjectGameInfo& game)
		{
			return {
				{ "title", game.Title },
				{ "version", game.Version },
				{ "company", game.Company },
				{ "copyright", game.Copyright },
				{ "icon", game.Icon.IsValid() ? UUIDToJson(game.Icon) : nlohmann::json(nullptr) } };
		}

		nlohmann::json DescribeFrameTimes(std::vector<double> frameTimes)
		{
			std::sort(frameTimes.begin(), frameTimes.end());
			const size_t count = frameTimes.size();
			const double median = count % 2 == 1 ? frameTimes[count / 2] : (frameTimes[count / 2 - 1] + frameTimes[count / 2]) * 0.5;
			const size_t percentileRank = (count * 95 + 99) / 100; // ceil(0.95 * count), at least 1
			double sum = 0.0;
			for (const double frameTime : frameTimes)
				sum += frameTime;
			return {
				{ "count", count },
				{ "medianMs", median },
				{ "meanMs", sum / static_cast<double>(count) },
				{ "p95Ms", frameTimes[percentileRank - 1] },
				{ "maxMs", frameTimes.back() } };
		}

		FrameTimeRecorder::FrameTimeRecorder(uint64_t firstMeasured, size_t expectedFrames)
			: m_FrameTimes(std::make_shared<std::vector<double>>()), m_FirstMeasured(firstMeasured)
		{
			m_FrameTimes->reserve(expectedFrames);
		}

		void FrameTimeRecorder::Update(const EditorContext& context)
		{
			const uint64_t recorded = context.GetRecordedFrameCount();
			if (recorded < m_FirstMeasured || recorded == m_LastRecorded)
				return;
			m_FrameTimes->push_back(context.GetLastFrameTime());
			m_LastRecorded = recorded;
		}

		nlohmann::json FrameTimeRecorder::Describe() const
		{
			return DescribeFrameTimes(*m_FrameTimes);
		}

		nlohmann::json ForceSchema()
		{
			return BoolSchema("Go on although the edited scene has unsaved changes, discarding them (default false: the command fails instead). "
				"Discarded changes are kept as recovery data of the project (scene.recoveryStatus), and the person at the editor is told who "
				"discarded them");
		}

		nlohmann::json DescribePrefabEdit(const EditorContext& context)
		{
			if (!context.IsEditingPrefab())
				return nullptr;
			const AssetHandle prefab = context.GetEditedPrefab();
			const AssetHandle parked = context.GetParkedSceneHandle();
			return {
				{ "prefab", UUIDToJson(prefab) },
				{ "path", context.GetSceneFile(prefab).second },
				{ "name", context.GetEditScene()->GetName() },
				{ "modified", context.IsSceneModified() },
				{ "outerScene", {
					{ "scene", parked.IsValid() ? UUIDToJson(parked) : nlohmann::json(nullptr) },
					{ "name", context.GetParkedScene()->GetName() },
					{ "modified", context.IsParkedSceneModified() } } } };
		}

		std::optional<EditorCommandResult> RefuseNestedInstance(const EditorContext& context, std::string_view placed)
		{
			if (!context.IsEditingPrefab())
				return std::nullopt;
			return EditorCommandResult::Fail(fmt::format("Prefabs do not nest yet: the prefab '{}' (prefab edit mode) cannot hold {}, which saving it would "
				"turn into a copy that no longer follows its prefab. Place it in the scene instead (prefab.endEdit first), or unpack an instance there "
				"(prefab.unpack), copy it (entity.copy) and paste the copy here (entity.paste)", context.GetEditScene()->GetName(), placed));
		}

		std::string DescribeOpenSceneDelete(const EditorContext& context, AssetHandle handle)
		{
			if (context.IsEditingPrefab() && handle == context.GetEditedPrefab())
				return "the prefab open in prefab edit mode, which cannot be deleted; go back to the scene first (prefab.endEdit)";
			if (context.IsEditingPrefab() && handle == context.GetParkedSceneHandle())
			{
				return fmt::format("the scene '{}', open behind the prefab edited in prefab edit mode, which cannot be deleted; go back (prefab.endEdit) "
					"and open another scene first", context.GetParkedScene()->GetName());
			}
			return "the open scene, which cannot be deleted; open another scene first";
		}

		std::optional<EditorCommandResult> CheckUnsavedChanges(const EditorContext& context, bool force, std::string_view action, DiscardScope scope)
		{
			if (force)
				return std::nullopt;
			// Both are named when both are at stake, so that one answer covers what force would discard.
			std::string settings;
			if (scope != DiscardScope::Scene && context.HasUnwrittenProjectSettings())
			{
				settings = fmt::format("The project file '{}' could not be written ({}): the project's settings changed since are only in the "
					"editor, and {} would discard them. Write it with project.save once the cause is fixed, or pass force: true to discard them",
					FileSystem::ToUTF8(context.GetProject()->GetProjectFile()), context.GetProjectFileError(), action);
			}
			if (scope == DiscardScope::Editor && context.HasUnwrittenPreferences())
			{
				const EditorPreferences& preferences = context.GetPreferences();
				settings += fmt::format("{}The preferences file '{}' could not be written ({}): the preferences changed since are only in the "
					"editor, and {} would discard them. Write it with preferences.save once the cause is fixed, or pass force: true to discard them",
					settings.empty() ? "" : ". ", FileSystem::ToUTF8(preferences.GetFile()), preferences.GetFileError(), action);
			}
			if (!context.HasUnsavedChanges())
			{
				if (settings.empty())
					return std::nullopt;
				return EditorCommandResult::Fail(std::move(settings));
			}
			const std::string& scene = context.GetEditScene()->GetName();
			std::string message;
			if (context.IsEditingPrefab())
			{
				// Prefab edit mode: the prefab's changes and the parked scene's are both at stake.
				const Ref<Scene> parked = context.GetParkedScene();
				const std::string prefab = fmt::format("the prefab '{}' (prefab edit mode)", scene);
				const std::string parkedScene = fmt::format("the scene '{}' parked behind it", parked->GetName());
				std::string unsaved;
				if (context.IsSceneModified() && context.IsParkedSceneModified())
					unsaved = fmt::format("Both {} and {} have", prefab, parkedScene);
				else
					unsaved = fmt::format("{} has", context.IsSceneModified() ? prefab : parkedScene);
				if (!unsaved.empty() && unsaved[0] == 't')
					unsaved[0] = 'T';
				message = fmt::format("{} unsaved changes, which {} would discard: go back to the scene first (prefab.endEdit {{save: true}} saves the "
					"prefab), save them, or pass force: true to discard them (they are kept as recovery data, scene.recoveryStatus)", unsaved, action);
			}
			else if (!context.HasProject())
			{
				message = fmt::format("The scene '{}' has unsaved changes, which {} would discard; without a project they cannot be saved: pass "
					"force: true to discard them", scene, action);
			}
			else
			{
				const char* save = context.GetSceneHandle().IsValid() ? "scene.save" : "scene.saveAs, as the scene was never saved";
				message = fmt::format("The scene '{}' has unsaved changes, which {} would discard: save them first ({}) or pass force: true to "
					"discard them (they are kept as recovery data, scene.recoveryStatus)", scene, action, save);
			}
			if (!settings.empty())
				message += ". " + settings;
			return EditorCommandResult::Fail(std::move(message));
		}

		EditorCommandHandler AfterSaves(EditorCommandHandler handler)
		{
			return [handler = std::move(handler)](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				if (!context.HasSavesInFlight())
					return handler(context, parameters);
				return EditorCommandResult::Defer([handler, parameters = nlohmann::json(parameters)](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					if (context.HasSavesInFlight())
						return std::nullopt;
					return handler(context, parameters);
				});
			};
		}

		EditorCommandHandler AfterAssetEditSaves(EditorCommandHandler handler)
		{
			return [handler = std::move(handler)](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				if (!context.GetDocumentSaver().IsSaving(DocumentSaveKind::AssetEdit))
					return handler(context, parameters);
				return EditorCommandResult::Defer([handler, parameters = nlohmann::json(parameters)](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					if (context.GetDocumentSaver().IsSaving(DocumentSaveKind::AssetEdit))
						return std::nullopt;
					return handler(context, parameters);
				});
			};
		}

		nlohmann::json DescribePlayState(const EditorContext& context)
		{
			return { { "state", SceneStateToString(context.GetSceneState()) }, { "paused", context.IsPaused() } };
		}

		nlohmann::json DescribeRunningScene(const EditorContext& context)
		{
			if (!context.IsPlaying())
				return nullptr;
			const EditorAssetManager* assets = context.GetAssetManager();
			auto metadataOf = [assets](AssetHandle asset)
			{
				return asset.IsValid() && assets ? assets->GetMetadata(asset) : std::nullopt;
			};
			Scene& scene = *context.GetActiveScene();
			const AssetHandle asset = context.GetRuntimeSceneAsset();
			const std::optional<AssetMetadata> metadata = metadataOf(asset);
			// A world's cells are sub-scenes too, as many as its sources keep: they are summed up under world, not listed.
			nlohmann::json world = nullptr;
			std::unordered_set<SubSceneID> cells;
			const WorldStreamingSystem* streaming = scene.IsRunning() ? scene.GetSystem<WorldStreamingSystem>() : nullptr;
			if (const WorldStreamer* streamer = streaming ? streaming->GetStreamer() : nullptr; streamer && streamer->GetWorld().IsValid())
			{
				std::vector<WorldActiveCell> active;
				streamer->GetActiveCells(active);
				for (const WorldActiveCell& cell : active)
				{
					if (const SubSceneID id = streamer->GetCellSubScene(cell.Key); id != 0)
						cells.insert(id);
				}
				const WorldStreamingStats stats = streamer->GetStats();
				world = { { "world", UUIDToJson(streamer->GetWorld()) }, { "cellsWanted", stats.CellsWanted }, { "cellsLoading", stats.CellsLoading },
					{ "cellsLoaded", stats.CellsLoaded }, { "cellsUnloading", stats.CellsUnloading }, { "cellsFailed", stats.CellsFailed } };
			}
			nlohmann::json subScenes = nlohmann::json::array();
			for (const SubSceneStatus& subScene : scene.GetSubScenes())
			{
				if (cells.contains(subScene.ID))
					continue;
				const std::optional<AssetMetadata> subSceneMetadata = metadataOf(subScene.Scene);
				subScenes.push_back({
					{ "id", subScene.ID },
					{ "scene", subScene.Scene.IsValid() ? UUIDToJson(subScene.Scene) : nlohmann::json(nullptr) },
					{ "name", subSceneMetadata ? nlohmann::json(subSceneMetadata->Name) : nlohmann::json(nullptr) },
					{ "state", SubSceneStateToString(subScene.State) },
					{ "entities", subScene.CreatedEntities } });
			}
			// The running game's physics, compactly: its body slots, the awake bodies and the last step's milliseconds (more in
			// physics.stats); null without a physics world.
			nlohmann::json physics = nullptr;
			if (const IPhysicsDiagnostics* diagnostics = scene.IsRunning() ? scene.GetService<IPhysicsDiagnostics>() : nullptr)
			{
				if (const PhysicsStepInfo step = diagnostics->GetStepInfo(); step.HasWorld)
					physics = { { "bodies", step.Bodies }, { "awake", step.AwakeBodies }, { "stepMs", step.StepMs } };
			}
			// What is drawn between the last two fixed steps (Scene::SetInterpolation): whether it is, how far between their poses
			// this frame draws, and how many entities.
			const nlohmann::json interpolation = { { "enabled", scene.IsInterpolating() }, { "stepAlpha", scene.GetStepAlpha() },
				{ "entities", scene.GetInterpolatedEntities().size() } };
			nlohmann::json switching = nullptr;
			if (context.IsRuntimeSceneLoading())
				switching = { { "scene", UUIDToJson(context.GetRuntimeSceneLoadTarget()) }, { "progress", context.GetRuntimeSceneLoadProgress() } };
			return {
				{ "scene", asset.IsValid() ? UUIDToJson(asset) : nlohmann::json(nullptr) },
				{ "name", scene.GetName() },
				{ "path", metadata ? nlohmann::json(metadata->Path) : nlohmann::json(nullptr) },
				{ "entityCount", scene.GetEntityCount() },
				{ "subScenes", std::move(subScenes) },
				{ "world", std::move(world) },
				{ "physics", std::move(physics) },
				{ "interpolation", interpolation },
				{ "switching", std::move(switching) } };
		}

		nlohmann::json DescribeSaves(const EditorContext& context)
		{
			nlohmann::json saves = nlohmann::json::array();
			for (const DocumentSaveStatus& status : context.GetSaveStatuses())
			{
				saves.push_back({ { "saveId", status.ID }, { "label", status.Label }, { "documents", status.Documents },
					{ "state", DocumentSaveStateToString(status.State) }, { "progress", status.Progress } });
			}
			return saves;
		}

		nlohmann::json DescribeAssetScan(const EditorContext& context)
		{
			const std::optional<AssetScanProgress> scan = context.GetAssetScanProgress();
			if (!scan)
				return nullptr;
			return { { "phase", AssetScanPhaseToString(scan->Phase) }, { "done", scan->Done }, { "total", scan->Total } };
		}

		std::string GetRunningCopyWarning(const EditorContext& context)
		{
			return fmt::format("The scene is running ({}): this change applies to the running copy and is discarded by play.stop",
				SceneStateToString(context.GetSceneState()));
		}

		EditorCommandResult FinishEdit(EditorContext& context, SceneEditTransaction& transaction, nlohmann::json value)
		{
			if (std::string error; !context.CheckSceneEditable(&error))
			{
				transaction.Rollback();
				return EditorCommandResult::Fail(std::move(error));
			}
			context.CommitEdit(transaction);
			if (!context.IsPlaying())
				return EditorCommandResult::Ok(std::move(value));
			if (!value.is_object())
				value = nlohmann::json::object();
			value["warning"] = GetRunningCopyWarning(context);
			EditorCommandResult result = EditorCommandResult::Ok(std::move(value));
			result.RunningCopy = true;
			return result;
		}

		EditorCommandResult RollBackEdit(SceneEditTransaction& transaction, std::string error, EditorCommandError kind)
		{
			transaction.Rollback();
			return EditorCommandResult::Fail(std::move(error), kind);
		}

		JobHandle SubmitEncodePNG(const Ref<EncodedImage>& encoded, bool base64)
		{
			return JobSystem::Submit([encoded, base64]()
			{
				std::string error;
				std::optional<std::vector<uint8_t>> png = ImageWriter::EncodePNG(encoded->Image, true, &error);
				if (!png)
				{
					encoded->Error = fmt::format("Encoding the picture as PNG failed: {}", error);
					return;
				}
				if (base64)
					encoded->Base64 = Base64::Encode(*png);
				encoded->Png = std::move(*png);
			});
		}

		JobHandle SubmitSavePNG(const Ref<EncodedImage>& encoded, const std::filesystem::path& path, bool overwrite)
		{
			return JobSystem::SubmitIO([encoded, path, overwrite]()
			{
				// Checked again: the file may have appeared since the command was given.
				if (!overwrite && FileSystem::Exists(path))
					encoded->SaveError = fmt::format("'{}' already exists (pass overwrite: true to replace it)", FileSystem::ToUTF8(path));
				else if (!FileSystem::CreateDirectories(path.parent_path()) || !FileSystem::WriteBytes(path, encoded->Png))
					encoded->SaveError = fmt::format("Cannot write the picture to '{}'", FileSystem::ToUTF8(path));
			});
		}

		std::optional<std::filesystem::path> ResolveOutputPath(const EditorContext& context, std::string_view path, std::string_view extension, bool overwrite,
			std::string* outError)
		{
			auto fail = [outError](std::string message) -> std::optional<std::filesystem::path>
			{
				if (outError)
					*outError = std::move(message);
				return std::nullopt;
			};

			if (path.empty())
				return fail("the path is empty");
			// "\\server\share", "//server" and the "\\?\" and "\\.\" device namespaces all start with two separators.
			auto isSeparator = [](char character) { return character == '/' || character == '\\'; };
			if (path.size() >= 2 && isSeparator(path[0]) && isSeparator(path[1]))
				return fail("network and device paths are not allowed");
			const std::filesystem::path file = FileSystem::FromUTF8(path);
			// Windows "C:file" (relative to the drive's current folder) and "\file" (on the current drive) are neither.
			if (!file.is_absolute() && (file.has_root_name() || file.has_root_directory()))
				return fail("the path must be relative or fully absolute (with its drive on Windows)");
			if (!StringUtils::EqualsIgnoreCase(FileSystem::ToUTF8(file.extension()), extension))
				return fail(fmt::format("the path must name a {} file", extension));
			// Windows opens devices for these names in any folder and with any extension.
			for (const std::filesystem::path& part : file.relative_path())
			{
				std::string name = StringUtils::ToLower(FileSystem::ToUTF8(part));
				name = name.substr(0, name.find('.'));
				const bool numbered = name.size() == 4 && (name.starts_with("com") || name.starts_with("lpt")) && name[3] >= '0' && name[3] <= '9';
				if (name == "con" || name == "prn" || name == "aux" || name == "nul" || name == "conin$" || name == "conout$" || numbered)
					return fail(fmt::format("'{}' is a reserved device name", FileSystem::ToUTF8(part)));
			}

			std::filesystem::path resolved = file;
			if (file.is_relative())
			{
				if (!context.HasProject())
					return fail("relative paths are relative to the project directory, and no project is open (pass an absolute path)");
				resolved = context.GetProject()->GetProjectDirectory() / file;
			}
			resolved = resolved.lexically_normal();

			std::error_code error;
			const std::filesystem::file_status status = std::filesystem::symlink_status(resolved, error);
			if (!error && std::filesystem::exists(status))
			{
				if (!std::filesystem::is_regular_file(status))
					return fail(fmt::format("'{}' exists and is not a regular file", FileSystem::ToUTF8(resolved)));
				if (!overwrite)
					return fail(fmt::format("'{}' already exists (pass overwrite: true to replace it)", FileSystem::ToUTF8(resolved)));
			}
			return resolved;
		}

		bool ApplyComponents(Entity entity, const nlohmann::json& components, std::string* outError, RotationHints* rotationHints)
		{
			auto fail = [outError](std::string message)
			{
				if (outError)
					*outError = std::move(message);
				return false;
			};

			if (!components.is_object())
				return fail("Components must be an object of the form {\"ComponentName\": {\"Property\": value}}");
			entt::registry& registry = entity.GetScene()->GetRegistry();
			for (const auto& [name, values] : components.items())
			{
				const ComponentInfo* info = ComponentRegistry::Find(name);
				if (!info || info->IsHidden() || HasFlag(info->Flags, ComponentFlags::NoSerialize))
					return fail(fmt::format("Unknown component '{}' (see component.list)", name));
				if (!values.is_object())
					return fail(fmt::format("{}: the values must be an object of property values", name));

				// Validated like the inspector: no read-only or runtime properties; references must point at existing
				// assets of the right type (handles or paths) and at entities of the scene. Null clears a reference.
				nlohmann::json resolved = nlohmann::json::object();
				std::vector<std::pair<std::string, glm::vec3>> eulerRotations;
				for (const auto& [key, value] : values.items())
				{
					const PropertyInfo* property = info->FindProperty(key);
					if (!property)
					{
						// Data that is not a property (e.g. script fields) is checked by the component's own deserializer.
						if (!info->DeserializeExtra)
							return fail(fmt::format("{}: unknown property '{}' (see component.list)", name, key));
						resolved[key] = value;
						continue;
					}
					if (property->IsReadOnly() || property->IsTransient())
						return fail(fmt::format("{}.{} cannot be set: it is {}", name, property->Name, property->IsReadOnly() ? "read-only" : "runtime state"));

					nlohmann::json converted = value;
					const std::optional<UUID> reference = value.is_null() ? std::optional<UUID>(UUID::Null()) : UUIDFromJson(value);
					const bool clearsReference = reference && !reference->IsValid();
					if (property->Type == PropertyType::Asset && !clearsReference)
					{
						const std::optional<FoundAsset> asset = value.is_string() ? FindAsset(value.get<std::string>())
							: (reference ? FindAsset(reference->ToString()) : std::nullopt);
						if (!asset)
							return fail(fmt::format("{}.{}: no asset {}", name, property->Name, value.dump()));
						if (property->AssetFilter != AssetType::None && asset->Type != property->AssetFilter)
						{
							return fail(fmt::format("{}.{}: {} is a {}, not a {}", name, property->Name, value.dump(), AssetTypeToString(asset->Type),
								AssetTypeToString(property->AssetFilter)));
						}
						converted = UUIDToJson(asset->Handle);
					}
					else if (property->Type == PropertyType::Entity && !clearsReference)
					{
						if (!reference || !entity.GetScene()->GetEntityByUUID(*reference))
							return fail(fmt::format("{}.{}: no entity {} in the scene", name, property->Name, value.dump()));
					}
					else if (HasFlag(property->Flags, PropertyFlags::PhysicsLayer) && value.is_string())
					{
						// Collision layers can be given by the names the project gives them (the scene's copy of its table).
						const PhysicsLayerSettings& layers = entity.GetScene()->GetPhysicsLayers();
						const std::optional<uint32_t> layer = layers.FindLayer(value.get<std::string>());
						if (!layer)
						{
							return fail(fmt::format("{}.{}: the project has no collision layer named {} (scene.info lists them; name one with "
								"project.setCollisionLayers)", name, property->Name, value.dump()));
						}
						converted = *layer;
					}
					// Commands refuse values out of a property's range, where the inspector clamps as it drags: an agent learns its
					// value was not taken instead of finding another one set.
					if (property->HasRange())
					{
						std::string rangeError;
						if (const std::optional<PropertyValue> parsed = PropertyValueFromJson(*property, converted); parsed && !property->IsInRange(*parsed, &rangeError))
							return fail(fmt::format("{}.{} {}", name, property->Name, rangeError));
					}
					if (property->Type == PropertyType::Quat)
					{
						const nlohmann::json* euler = value.is_object() && value.contains("Euler") ? &value["Euler"] : (value.is_array() && value.size() == 3 ? &value : nullptr);
						if (euler && euler->is_array() && euler->size() == 3 && std::all_of(euler->begin(), euler->end(), [](const nlohmann::json& item) { return item.is_number(); }))
							eulerRotations.emplace_back(property->Name, glm::vec3((*euler)[0].get<float>(), (*euler)[1].get<float>(), (*euler)[2].get<float>()));
					}
					resolved[property->Name] = std::move(converted);
				}

				std::string error;
				if (!ComponentAccess::AddComponent(entity, *info, &error))
					return fail(fmt::format("{}: {}", name, error));
				if (!ComponentAccess::Deserialize(*info, info->Get(registry, entity.GetHandle()), resolved, true, &error))
					return fail(error);
				info->MarkModified(registry, entity.GetHandle());
				for (const auto& [property, angles] : eulerRotations)
				{
					if (rotationHints)
						rotationHints->Record(entity.GetUUID(), info->Name, property, angles);
				}
			}
			return true;
		}

		std::string MakeUniqueAssetPath(const EditorAssetManager& assets, std::string_view folder, std::string_view name, std::string_view extension,
			std::string_view fallback)
		{
			// What file names cannot hold becomes '_'; spaces around the name and dots at its end go.
			std::string fileName;
			for (char character : name)
			{
				const auto value = static_cast<unsigned char>(character);
				fileName.push_back(value < 0x20 || value == 0x7F || std::string_view("<>:\"/\\|?*").find(character) != std::string_view::npos ? '_' : character);
			}
			while (!fileName.empty() && fileName.front() == ' ')
				fileName.erase(fileName.begin());
			while (!fileName.empty() && (fileName.back() == ' ' || fileName.back() == '.'))
				fileName.pop_back();
			// Long names are cut at a character boundary, leaving room for the extension and a number.
			constexpr size_t c_MaxNameBytes = 96;
			if (fileName.size() > c_MaxNameBytes)
			{
				size_t size = c_MaxNameBytes;
				while (size > 0 && (static_cast<unsigned char>(fileName[size]) & 0xC0) == 0x80)
					size--;
				fileName.resize(size);
				while (!fileName.empty() && (fileName.back() == ' ' || fileName.back() == '.'))
					fileName.pop_back();
			}
			if (!Project::IsValidName(fileName))
				fileName = std::string(fallback);
			const std::string prefix = folder.empty() ? std::string() : std::string(folder) + "/";
			const std::filesystem::path unique = FileSystem::GetUniquePath(assets.GetAssetDirectory() / FileSystem::FromUTF8(prefix + fileName + std::string(extension)));
			return prefix + FileSystem::ToUTF8(unique.filename());
		}

	}

}
