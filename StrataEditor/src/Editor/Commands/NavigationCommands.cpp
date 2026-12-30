#include "Editor/AssetEdit.h"
#include "Editor/AssetFileAction.h"
#include "Editor/CommandUtils.h"
#include "Editor/DocumentSaver.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNavDoors.h"
#include "Editor/EditorNavMesh.h"
#include "Editor/SceneEdit.h"
#include "Editor/UndoStack.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Navigation/NavMeshBuilder.h>
#include <Strata/Navigation/NavMeshQuery.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/StaticGeometry.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The navigation commands (DeveloperGuide "Navigation"): navigation.bake bakes the scene's NavMesh Surface into its NavMesh
// asset in the background, navigation.status says what each surface has, navigation.findPath and navigation.closestPoint
// query the navigation mesh of the scene shown (edited or running), navigation.clear lets a surface name no asset.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// How long a bake waits for the meshes of static colliders that are still loading before it bakes without them.
		constexpr auto c_MaxMeshWait = std::chrono::seconds(30);
		// The most cells of clearance Recast represents (rcCompactSpan::h has 8 bits).
		constexpr uint32_t c_MaxClearanceCells = 255;
		// How long a query waits for the navigation mesh asset to load.
		constexpr auto c_MaxQueryWait = std::chrono::seconds(10);

		nlohmann::json ToJson(const glm::vec3& value)
		{
			return nlohmann::json::array({ value.x, value.y, value.z });
		}

		const char* PathStatusToString(NavPathStatus status)
		{
			switch (status)
			{
				case NavPathStatus::Complete: return "complete";
				case NavPathStatus::Partial:  return "partial";
				case NavPathStatus::NoPath:   return "noPath";
				case NavPathStatus::Invalid:  return "invalid";
				case NavPathStatus::NotReady: return "notReady";
			}
			return "invalid";
		}

		const char* AssetStateToName(AssetState state)
		{
			switch (state)
			{
				case AssetState::Unloaded: return "unloaded";
				case AssetState::Loading:  return "loading";
				case AssetState::Ready:    return "ready";
				case AssetState::Failed:   return "failed";
			}
			return "unloaded";
		}

		// The surface a command works on: the named entity (which must have a NavMesh Surface), else the scene's
		// (FindNavMeshSurface). Invalid, with the reason, when there is none.
		Entity ResolveSurface(Scene& scene, CommandArguments& arguments, std::string& outError)
		{
			const Entity named = arguments.FindEntity(scene, "entity");
			if (!arguments.IsValid())
				return {};
			if (named)
			{
				if (!named.HasComponent<NavMeshSurfaceComponent>())
					outError = fmt::format("'{}' has no NavMesh Surface component", named.GetName());
				return named.HasComponent<NavMeshSurfaceComponent>() ? named : Entity();
			}
			const Entity surface = FindNavMeshSurface(scene);
			if (!surface)
				outError = "The scene has no active NavMesh Surface: add one (Create > Navigation > Surface, which fits it to the level) to say where agents walk";
			return surface;
		}

		// A three-number parameter (required unless a fallback is given).
		std::optional<glm::vec3> ReadPoint(const nlohmann::json& parameters, const char* name, std::string& outError)
		{
			const auto it = parameters.find(name);
			const std::optional<glm::vec3> point = it != parameters.end() ? ReadVec3(*it) : std::nullopt;
			if (!point)
				outError = fmt::format("Parameter '{}' must be three finite numbers [x, y, z]", name);
			return point;
		}

		// Warnings about what the surface's settings mean for the scene's characters and the bake's grid.
		void AddSettingsWarnings(Scene& scene, const NavMeshBuildSettings& settings, std::vector<std::string>& warnings)
		{
			uint32_t wider = 0;
			uint32_t higher = 0;
			float widest = 0.0f;
			float highest = 0.0f;
			std::string widestName;
			std::string highestName;
			for (const auto [handle, controller] : scene.GetRegistry().view<CharacterControllerComponent>().each())
			{
				const Entity entity(handle, &scene);
				if (!scene.IsActiveInHierarchy(entity))
					continue;
				if (controller.Radius > settings.AgentRadius + 1e-4f)
				{
					wider++;
					if (controller.Radius > widest)
					{
						widest = controller.Radius;
						widestName = entity.GetName();
					}
				}
				if (controller.StepHeight > settings.MaxClimb + 1e-4f)
				{
					higher++;
					if (controller.StepHeight > highest)
					{
						highest = controller.StepHeight;
						highestName = entity.GetName();
					}
				}
			}
			// What to set, and the character that needs it, so that the person does not have to look for it.
			if (wider > 0)
				warnings.push_back(fmt::format("{} character controller(s) are wider than the surface's Agent Radius ({} m): paths may lead them through "
					"gaps they do not fit. Set Agent Radius to {} m (the widest: '{}')", wider, settings.AgentRadius, widest, widestName));
			if (higher > 0)
				warnings.push_back(fmt::format("{} character controller(s) step higher than the surface's Max Climb ({} m): they can climb steps the "
					"navigation mesh leaves out. Set Max Climb to {} m (the highest: '{}')", higher, settings.MaxClimb, highest, highestName));
			// Recast keeps a span's clearance in 8 bits: an agent taller than 255 cells fits nowhere.
			const NavMeshBuildSettings sanitized = settings.Sanitized();
			if (std::ceil(sanitized.AgentHeight / sanitized.CellHeight) > static_cast<float>(c_MaxClearanceCells))
				warnings.push_back(fmt::format("Agent Height {} m is more than {} cells of Cell Height {} m, which the bake cannot represent: nothing "
					"is walkable. Raise Cell Height to at least {:.3f} m", sanitized.AgentHeight, c_MaxClearanceCells, sanitized.CellHeight,
					sanitized.AgentHeight / static_cast<float>(c_MaxClearanceCells)));
			const float baked = settings.GetTileWorldSize();
			if (std::abs(baked - settings.TileSize) > 1e-3f)
				warnings.push_back(fmt::format("Tile Size {} m is not a whole number of cells of {} m: tiles are {} m", settings.TileSize, settings.CellSize, baked));
		}

		enum class BakeStage : uint8_t
		{
			WaitMeshes = 0, // Meshes of static colliders are loading
			Bake,           // The tiles are built in the background
			Save            // The asset's file is written
		};

		// What a navigation.bake's poll owns.
		struct BakeSession
		{
			BakeStage Stage = BakeStage::WaitMeshes;
			std::weak_ptr<AssetManagerBase> Assets;
			Ref<Scene> EditScene; // The scene baked: the bake applies only while it is still the edited scene
			UUID Surface = UUID::Null();
			std::string SurfaceName;
			NavMeshBuildSettings Settings;
			AABB Bounds;
			bool Stale = false; // scope "stale": tiles of the asset whose input did not change are kept
			// The command's gathering: the bake starts from it when every mesh was there (else it gathers again once they are).
			std::vector<StaticGeometryShape> Shapes;
			bool HasShapes = false;
			std::vector<NavDoorShape> Doors; // Gathered with the shapes
			std::vector<BakedDoorName> DoorNames;
			double GatherMilliseconds = 0.0; // Main thread: reading the scene's static geometry
			std::vector<AssetHandle> PendingMeshes;
			std::chrono::steady_clock::time_point MeshDeadline;
			Ref<NavMeshBake> Bake;
			std::vector<std::string> Warnings;
			// The asset written: the surface's, or one reserved next to the scene (Created).
			AssetHandle Target = AssetHandle::Null();
			std::string Path;
			bool Created = false;
			uint64_t Save = 0;
			Ref<DocumentSaveStatus> Written; // A created asset's save, once it ended
			Ref<NavMeshAsset> NavMesh;
			uint32_t BakedDoors = 0;
		};

		// What the bake reads of the scene: its static geometry and its doors, as they stand now.
		void GatherBakeInput(BakeSession& session, std::vector<StaticGeometryShape>& outShapes, std::vector<AssetHandle>& outPending)
		{
			const auto start = std::chrono::steady_clock::now();
			Scene& scene = *session.EditScene;
			StaticGeometryRegistry::Gather(scene, session.Bounds, outShapes, outPending);
			session.Doors.clear();
			GatherNavDoors(scene, session.Bounds, session.Doors);
			session.DoorNames.clear();
			for (const NavDoorShape& door : session.Doors)
				session.DoorNames.push_back({ door.ID, scene.GetEntityByUUID(door.ID).GetName() });
			LeaveOutNavDoors(scene, session.Doors, outShapes);
			session.GatherMilliseconds += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		}

		// Ends a bake session: the editor bakes again from now on.
		EditorCommandResult EndBake(EditorContext& context, BakeSession& session, EditorCommandResult result)
		{
			if (context.GetNavMesh().GetBakingSurface() == session.Surface)
				context.GetNavMesh().SetBaking(UUID::Null());
			if (session.Bake)
				session.Bake->Cancel();
			return result;
		}

		// Whether the bake may still change the scene and the project it started in.
		std::optional<std::string> CheckBakeTarget(EditorContext& context, const BakeSession& session, EditorAssetManager*& outAssets)
		{
			const Ref<AssetManagerBase> manager = session.Assets.lock();
			outAssets = context.GetAssetManager();
			if (!manager || manager.get() != outAssets)
				return std::string("The project was closed while the navigation mesh was baked");
			if (context.GetEditScene() != session.EditScene)
				return std::string("Another scene was opened while the navigation mesh was baked");
			if (context.IsPlaying())
				return std::string("Play started while the navigation mesh was baked: stop playing and bake again");
			const Entity surface = session.EditScene->GetEntityByUUID(session.Surface);
			if (!surface || !surface.HasComponent<NavMeshSurfaceComponent>())
				return fmt::format("The surface '{}' was deleted while its navigation mesh was baked", session.SurfaceName);
			return std::nullopt;
		}

		// The new asset's path: <scene folder>/<scene name>.stnavmesh, with " (2)" and so on while that is taken. Reserved for the
		// save; null with the reason when no name could be reserved.
		AssetHandle ReserveBakeAsset(EditorAssetManager& assets, const std::string& scenePath, std::string& outPath, std::string& outError)
		{
			const std::filesystem::path path = FileSystem::FromUTF8(scenePath);
			const std::string folder = FileSystem::ToUTF8(path.parent_path());
			const std::string stem = FileSystem::ToUTF8(path.stem());
			for (int attempt = 1; attempt <= 100; attempt++)
			{
				const std::string name = attempt == 1 ? stem : fmt::format("{} ({})", stem, attempt);
				const std::string candidate = folder.empty() ? name + ".stnavmesh" : fmt::format("{}/{}.stnavmesh", folder, name);
				// Refused where a file or an asset is: the next name is tried.
				const AssetHandle handle = assets.ReserveNativeAsset(candidate, UUID::Null(), &outError);
				if (handle.IsValid())
				{
					outPath = assets.GetReservedPath(handle);
					return handle;
				}
			}
			outError = fmt::format("no name next to '{}' could be reserved (the last: {})", scenePath, outError);
			return AssetHandle::Null();
		}

		nlohmann::json DescribeBake(const BakeSession& session, const NavMeshBakeResult& result)
		{
			nlohmann::json warnings = nlohmann::json::array();
			for (const std::string& warning : session.Warnings)
				warnings.push_back(warning);
			return { { "entity", UUIDToJson(session.Surface) }, { "asset", UUIDToJson(session.Target) }, { "path", session.Path },
				{ "created", session.Created }, { "tiles", session.NavMesh ? session.NavMesh->Tiles.size() : 0 },
				{ "tilesBuilt", result.TilesBuilt }, { "tilesReused", result.TilesReused },
				{ "polygons", session.NavMesh ? session.NavMesh->GetPolygonCount() : 0 }, { "doors", session.BakedDoors }, { "triangles", result.TriangleCount },
				{ "milliseconds", result.Milliseconds }, { "gatherMilliseconds", session.GatherMilliseconds }, { "warnings", std::move(warnings) } };
		}

		// The bake made its tiles: the asset's file is written (a new asset reserved next to the scene).
		std::optional<EditorCommandResult> StartSave(EditorContext& context, BakeSession& session)
		{
			const NavMeshBakeResult& result = session.Bake->GetResult();
			if (!result.NavMesh)
				return EndBake(context, session, EditorCommandResult::Fail(fmt::format("Baking the navigation mesh failed: {}", result.Error)));
			for (const std::string& warning : result.Warnings)
				session.Warnings.push_back(warning);
			if (result.NavMesh->Tiles.empty())
				session.Warnings.push_back("No walkable surface was found: the static colliders on the surface's Include Layers have no floor "
					"wide and flat enough for its agent (or there are none)");
			session.NavMesh = result.NavMesh;
			for (std::string& warning : DescribeBakedDoors(*session.NavMesh, session.DoorNames))
				session.Warnings.push_back(std::move(warning));
			session.BakedDoors = static_cast<uint32_t>(std::count_if(session.NavMesh->Doors.begin(), session.NavMesh->Doors.end(),
				[](const NavBakedDoor& door) { return door.Ground == NavDoorGround::Marked || door.Ground == NavDoorGround::Beside; }));

			EditorAssetManager* assets = nullptr;
			if (std::optional<std::string> problem = CheckBakeTarget(context, session, assets))
				return EndBake(context, session, EditorCommandResult::Fail(std::move(*problem)));
			const Entity surface = session.EditScene->GetEntityByUUID(session.Surface);
			const AssetHandle current = surface.GetComponent<NavMeshSurfaceComponent>().NavMesh;
			std::string error;
			if (current.IsValid() && assets->GetMetadata(current))
			{
				// Later bakes write the surface's asset again: derived data, no undo step. The baked object is published as it is
				// (the job serialized it), so that nothing reads the bytes again on the main thread.
				session.Target = current;
				session.Path = assets->GetMetadata(current)->Path;
				if (!AssetEdit::SaveObject(context, current, result.NavMesh, result.Document, &error, &session.Save))
					return EndBake(context, session, EditorCommandResult::Fail(fmt::format("The navigation mesh could not be saved: {}", error)));
				session.Stage = BakeStage::Save;
				return std::nullopt;
			}

			const std::optional<AssetMetadata> scene = assets->GetMetadata(context.GetSceneHandle());
			if (!scene)
				return EndBake(context, session, EditorCommandResult::Fail("Save the scene first (File > Save Scene As, or scene.saveAs): its navigation mesh is written next to it"));
			session.Target = ReserveBakeAsset(*assets, scene->Path, session.Path, error);
			if (!session.Target.IsValid())
				return EndBake(context, session, EditorCommandResult::Fail(fmt::format("The navigation mesh could not be created: {}", error)));
			session.Created = true;
			DocumentSaveRequest request;
			DocumentSaveItem& item = request.Items.emplace_back();
			item.Asset = session.Target;
			item.NewPath = session.Path;
			item.Document = result.Document;
			request.Label = session.Path;
			request.Kind = DocumentSaveKind::AssetEdit;
			const Ref<DocumentSaveStatus> written = CreateRef<DocumentSaveStatus>();
			session.Written = written;
			session.Save = context.GetDocumentSaver().Submit(std::move(request), [written](const DocumentSaveStatus& status) { *written = status; }, &error);
			if (session.Save == 0)
			{
				assets->ReleaseNativeAssetReservation(session.Target);
				return EndBake(context, session, EditorCommandResult::Fail(fmt::format("'{}' cannot be saved: {}", session.Path, error)));
			}
			session.Stage = BakeStage::Save;
			return std::nullopt;
		}

		// The file is written: a created asset becomes the surface's NavMesh in one undo step with its file.
		std::optional<EditorCommandResult> FinishSave(EditorContext& context, BakeSession& session)
		{
			const NavMeshBakeResult& result = session.Bake->GetResult();
			if (!session.Created)
			{
				// Polled without a copy of the status; read once the save ended (gone from the kept ones: it was written).
				if (context.GetDocumentSaver().IsSaving(session.Target))
					return std::nullopt;
				const std::optional<DocumentSaveStatus> status = context.GetDocumentSaver().GetStatus(session.Save);
				if (status && status->State == DocumentSaveState::Failed)
					return EndBake(context, session, EditorCommandResult::Fail(fmt::format("'{}' could not be written: {}", session.Path, status->Error)));
			}
			else
			{
				if (!session.Written->IsFinished())
					return std::nullopt;
				if (session.Written->State == DocumentSaveState::Failed)
					return EndBake(context, session, EditorCommandResult::Fail(fmt::format("'{}' could not be written: {}", session.Path, session.Written->Error)));
			}

			EditorAssetManager* assets = nullptr;
			if (std::optional<std::string> problem = CheckBakeTarget(context, session, assets))
			{
				const std::string kept = session.Created ? fmt::format(" ('{}' was written; delete it or name it in the surface's NavMesh)", session.Path) : std::string();
				return EndBake(context, session, EditorCommandResult::Fail(*problem + kept));
			}
			if (session.Created)
			{
				// The baked object is what the file holds: published, so that nothing reads the file again.
				std::string error;
				if (!assets->ReplaceLoadedAsset(session.Target, session.NavMesh, &error))
					ST_TRACE("navigation.bake: '{}' loads from its file ({})", session.Path, error);
				Scene& scene = *session.EditScene;
				Entity surface = scene.GetEntityByUUID(session.Surface);
				Scope<EditorActionGroup> step = CreateScope<EditorActionGroup>(fmt::format("Bake navigation of {}", SceneEdit::QuoteName(scene.GetName())));
				step->Add(CreateScope<AssetCreateAction>(*assets, fmt::format("Create {}", session.Path), session.Target, session.Path));
				SceneEditTransaction transaction(scene, step->GetName(), {});
				transaction.Track(session.Surface);
				surface.GetComponent<NavMeshSurfaceComponent>().NavMesh = session.Target;
				surface.MarkModified<NavMeshSurfaceComponent>();
				context.UpdatePrefabOverrides(transaction);
				step->Add(transaction.TakeAction());
				context.GetUndoStack().Record(std::move(step));
			}

			NavMeshBakeReport report;
			report.Surface = session.Surface;
			report.NavMesh = session.Target;
			report.Tiles = static_cast<uint32_t>(session.NavMesh->Tiles.size());
			report.TilesBuilt = result.TilesBuilt;
			report.TilesReused = result.TilesReused;
			report.Polygons = session.NavMesh->GetPolygonCount();
			report.Triangles = result.TriangleCount;
			report.Milliseconds = result.Milliseconds;
			report.Warnings = session.Warnings;
			report.When = std::chrono::steady_clock::now();
			context.GetNavMesh().SetLastBake(std::move(report));
			const nlohmann::json answer = DescribeBake(session, result);
			return EndBake(context, session, EditorCommandResult::Ok(answer));
		}

		std::optional<EditorCommandResult> PollBake(EditorContext& context, BakeSession& session)
		{
			if (session.Stage == BakeStage::WaitMeshes)
			{
				const Ref<AssetManagerBase> manager = session.Assets.lock();
				if (!manager || manager.get() != context.GetAssetManager())
					return EndBake(context, session, EditorCommandResult::Fail("The project was closed while the navigation mesh was baked"));
				bool loading = false;
				for (const AssetHandle mesh : session.PendingMeshes)
				{
					// Requested every frame while it loads, as what is used is.
					manager->GetAsset(mesh);
					const AssetState state = manager->GetAssetState(mesh);
					loading = loading || state == AssetState::Loading || state == AssetState::Unloaded;
				}
				const bool expired = std::chrono::steady_clock::now() >= session.MeshDeadline;
				if (loading && !expired)
					return std::nullopt;
				EditorAssetManager* assets = nullptr;
				if (std::optional<std::string> problem = CheckBakeTarget(context, session, assets))
					return EndBake(context, session, EditorCommandResult::Fail(std::move(*problem)));
				std::vector<StaticGeometryShape> shapes;
				std::vector<AssetHandle> pending;
				if (session.HasShapes)
					shapes = std::move(session.Shapes);
				else
					GatherBakeInput(session, shapes, pending);
				if (!pending.empty())
					session.Warnings.push_back(fmt::format("{} mesh(es) of static colliders could not be loaded in time and are not in the navigation mesh",
						pending.size()));
				std::vector<Ref<const NavTileData>> previous;
				if (session.Stale)
				{
					const Entity surface = session.EditScene->GetEntityByUUID(session.Surface);
					const AssetHandle current = surface.GetComponent<NavMeshSurfaceComponent>().NavMesh;
					if (const Ref<NavMeshAsset> asset = current.IsValid() ? manager->GetAsset<NavMeshAsset>(current) : nullptr)
						previous = asset->Tiles;
				}
				session.Bake = NavMeshBake::Start(std::move(shapes), session.Settings, session.Bounds, std::move(previous), std::move(session.Doors));
				session.Stage = BakeStage::Bake;
				return std::nullopt;
			}
			if (session.Stage == BakeStage::Bake)
			{
				if (!session.Bake->IsDone())
					return std::nullopt;
				return StartSave(context, session);
			}
			return FinishSave(context, session);
		}

		// The surface's state as navigation.status reports it.
		nlohmann::json DescribeSurface(EditorContext& context, Scene& scene, Entity entity, Entity used)
		{
			const NavMeshSurfaceComponent& surface = entity.GetComponent<NavMeshSurfaceComponent>();
			nlohmann::json result = { { "entity", UUIDToJson(entity.GetUUID()) }, { "name", entity.GetName() },
				{ "active", scene.IsActiveInHierarchy(entity) }, { "used", entity == used }, { "asset", nullptr }, { "path", nullptr }, { "state", "none" },
				{ "tiles", 0 }, { "polygons", 0 }, { "settingsChanged", false }, { "doorsChanged", 0 }, { "bakedWith", nullptr }, { "lastBake", nullptr },
				{ "baking", context.GetNavMesh().GetBakingSurface() == entity.GetUUID() } };
			AssetManagerBase* manager = scene.GetAssetManager();
			if (surface.NavMesh.IsValid() && manager)
			{
				result["asset"] = UUIDToJson(surface.NavMesh);
				if (const std::optional<AssetMetadata> metadata = manager->GetMetadata(surface.NavMesh))
					result["path"] = metadata->Path;
				const Ref<NavMeshAsset> asset = manager->GetAsset<NavMeshAsset>(surface.NavMesh);
				result["state"] = AssetStateToName(manager->GetAssetState(surface.NavMesh));
				if (asset)
				{
					const NavMeshBuildSettings& baked = asset->Settings;
					result["tiles"] = asset->Tiles.size();
					result["polygons"] = asset->GetPolygonCount();
					result["settingsChanged"] = !(baked == surface.GetBuildSettings());
					// Playing, doors swing: the edited scene's places count.
					result["doorsChanged"] = context.IsPlaying() ? 0u : CountChangedNavDoors(scene, entity, *asset);
					result["bakedWith"] = { { "agentRadius", baked.AgentRadius }, { "agentHeight", baked.AgentHeight }, { "maxClimb", baked.MaxClimb },
						{ "maxSlope", baked.MaxSlope }, { "cellSize", baked.CellSize }, { "cellHeight", baked.CellHeight }, { "tileSize", baked.TileSize } };
				}
			}
			if (const NavMeshBakeReport* report = context.GetNavMesh().FindLastBake(entity.GetUUID()))
			{
				const double secondsAgo = std::chrono::duration<double>(std::chrono::steady_clock::now() - report->When).count();
				result["lastBake"] = { { "tiles", report->Tiles }, { "tilesBuilt", report->TilesBuilt }, { "tilesReused", report->TilesReused },
					{ "polygons", report->Polygons }, { "milliseconds", report->Milliseconds }, { "secondsAgo", secondsAgo }, { "warnings", report->Warnings } };
			}
			return result;
		}

		// Runs a query on the navigation mesh of the scene shown, waiting (deferred) while its asset loads.
		template<typename Query>
		EditorCommandResult RunQuery(EditorContext& context, Query query)
		{
			const Ref<Scene>& scene = context.GetActiveScene();
			uint32_t surfaces = 0;
			const Entity surface = FindNavMeshSurface(*scene, &surfaces);
			if (!surface)
				return EditorCommandResult::Fail("The scene has no active NavMesh Surface: add one and bake it (navigation.bake)");
			const AssetHandle handle = surface.GetComponent<NavMeshSurfaceComponent>().NavMesh;
			if (!handle.IsValid())
				return EditorCommandResult::Fail(fmt::format("The NavMesh Surface of '{}' has no navigation mesh yet: bake it (navigation.bake)", surface.GetName()));
			if (const NavMeshQuery* navMesh = context.GetNavMesh().GetQuery(*scene))
				return query(*navMesh, *scene);
			const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + c_MaxQueryWait;
			const std::weak_ptr<Scene> shown = scene;
			return EditorCommandResult::Defer([shown, deadline, query](EditorContext& pollContext) -> std::optional<EditorCommandResult>
			{
				const Ref<Scene> scene = shown.lock();
				if (!scene || scene != pollContext.GetActiveScene())
					return EditorCommandResult::Fail("The scene changed while its navigation mesh loaded");
				if (const NavMeshQuery* navMesh = pollContext.GetNavMesh().GetQuery(*scene))
					return query(*navMesh, *scene);
				const Entity surface = FindNavMeshSurface(*scene);
				const AssetHandle handle = surface ? surface.GetComponent<NavMeshSurfaceComponent>().NavMesh : AssetHandle::Null();
				AssetManagerBase* manager = scene->GetAssetManager();
				const AssetState state = handle.IsValid() && manager ? manager->GetAssetState(handle) : AssetState::Failed;
				if (state == AssetState::Failed || state == AssetState::Ready)
				{
					const std::string reason = handle.IsValid() && manager ? manager->GetAssetError(handle) : std::string("the surface names no asset");
					return EditorCommandResult::Fail(fmt::format("The navigation mesh cannot be used: {}", reason.empty() ? std::string("see the log") : reason));
				}
				if (std::chrono::steady_clock::now() >= deadline)
					return EditorCommandResult::Fail("The navigation mesh did not load within 10 seconds");
				return std::nullopt;
			});
		}

	}

	void RegisterNavigationCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "navigation.bake",
			"Bakes the scene's navigation mesh: the walkable surface of the static colliders (static bodies and colliders without a "
			"dynamic body, on the surface's Include Layers, within its bounds when Use Bounds is on) for the agent its NavMesh Surface "
			"describes (radius, height, climb, slope), in tiles built in the background, and marks the doorways of the Nav Doors (where they "
			"stand now: shut; their own colliders are no walls), which the game opens and shuts without a bake. The first bake writes <scene folder>/<scene "
			"name>.stnavmesh (' (n)' added when taken) and sets the surface's NavMesh to it in one undo step; later bakes write the "
			"surface's asset again and add no undo step (the navigation mesh is derived data). scope \"stale\" keeps the tiles whose input "
			"did not change (the default \"all\" builds every tile). Answers once the file is written; the Navigation overlay "
			"(viewport.setSettings navigation) and the next play use it at once. Refused while playing, while the scene is being opened, "
			"for a scene never saved, while another bake runs, and for a scene without a NavMesh Surface. Returns {entity, asset, path, "
			"created, tiles, tilesBuilt, tilesReused, polygons, doors (Nav Doors with a doorway in the mesh), triangles (of the static geometry), milliseconds (the background bake), "
			"gatherMilliseconds (reading the scene's static colliders on the main thread), warnings (meshes not "
			"loaded in time, characters wider than the agent, no walkable surface, doors that stand on none or that agents pass beside)}.",
			ObjectSchema({ { "entity", EntitySchema("The NavMesh Surface to bake (default: the scene's, the active one of the lowest ID)") },
				{ "scope", [] {
					nlohmann::json schema = StringSchema("\"all\" (default): build every tile. \"stale\": keep the tiles whose settings, geometry and doors did not change");
					schema["enum"] = { "all", "stale" };
					return schema;
				}() } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				std::string error;
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: navigation.bake bakes the edited scene");
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				const std::string scope = arguments.GetString("scope", "all");
				const Entity surface = ResolveSurface(*scene, arguments, error);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (scope != "all" && scope != "stale")
					return EditorCommandResult::InvalidParameters("Parameter 'scope' must be \"all\" or \"stale\"");
				if (!surface)
					return EditorCommandResult::Fail(std::move(error));
				if (!context.GetSceneHandle().IsValid() || !assets->GetMetadata(context.GetSceneHandle()))
					return EditorCommandResult::Fail("Save the scene first (File > Save Scene As, or scene.saveAs): its navigation mesh is written next to it");
				if (context.GetNavMesh().IsBaking())
					return EditorCommandResult::Fail("A navigation bake is running: wait until it finishes");
				const NavMeshSurfaceComponent& component = surface.GetComponent<NavMeshSurfaceComponent>();
				if (component.NavMesh.IsValid())
				{
					const std::optional<AssetMetadata> metadata = assets->GetMetadata(component.NavMesh);
					if (metadata && (metadata->Type != AssetType::NavMesh || metadata->IsBuiltin() || metadata->IsSubAsset()))
						return EditorCommandResult::Fail(fmt::format("The surface's NavMesh names '{}', which is not a navigation mesh of the project", metadata->Name));
				}

				Ref<BakeSession> session = CreateRef<BakeSession>();
				session->Assets = assets->weak_from_this();
				session->EditScene = scene;
				session->Surface = surface.GetUUID();
				session->SurfaceName = surface.GetName();
				session->Settings = component.GetBuildSettings();
				const glm::vec3 position = glm::vec3(scene->GetWorldTransform(surface)[3]);
				session->Bounds = component.GetBakeBounds(position);
				session->Stale = scope == "stale";
				session->MeshDeadline = std::chrono::steady_clock::now() + c_MaxMeshWait;
				AddSettingsWarnings(*scene, session->Settings, session->Warnings);
				// The shapes the bake starts from when every mesh is there; else this gathering requests the meshes, and the
				// shapes are gathered again once they have loaded.
				GatherBakeInput(*session, session->Shapes, session->PendingMeshes);
				session->HasShapes = session->PendingMeshes.empty();
				if (!session->HasShapes)
					session->Shapes.clear();
				context.GetNavMesh().SetBaking(session->Surface);
				return EditorCommandResult::Defer([session](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					return PollBake(pollContext, *session);
				});
			} }));

		registry.Register({ "navigation.status",
			"The scene's navigation surfaces (the scene shown: the running one while playing): for each NavMesh Surface {entity, name, active, "
			"used (the surface agents and queries use: the active one of the lowest ID), asset (null: never baked), path, state (none, "
			"unloaded, loading, ready, failed), tiles, polygons, settingsChanged (the surface's settings differ from those it was baked "
			"with: bake again), doorsChanged (how many Nav Doors were made, moved or resized since the bake: bake again), bakedWith {agentRadius, agentHeight, maxClimb, maxSlope, cellSize, cellHeight, tileSize}, lastBake (this "
			"session's: {tiles, tilesBuilt, tilesReused, polygons, milliseconds, secondsAgo, warnings}, or null), baking}, and for each Nav Door "
			"{entity, name, active, open, waitDistance, polygons (of its doorway in the mesh the scene uses; 0: agents take no notice of it), "
			"state (shut, open, or what keeps it from working: inactive, noSurface, notBaked, loading, failed, noSize, outOfBounds, new, changed, "
			"beside, blocked, otherHeight, noGround, tooMany), message (the state in words, with what to do)}. Changes nothing.",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				const Ref<Scene>& scene = context.GetActiveScene();
				const Entity used = FindNavMeshSurface(*scene);
				nlohmann::json surfaces = nlohmann::json::array();
				for (const auto handle : scene->GetRegistry().view<NavMeshSurfaceComponent>())
					surfaces.push_back(DescribeSurface(context, *scene, Entity(handle, scene.get()), used));
				const AssetHandle handle = used ? used.GetComponent<NavMeshSurfaceComponent>().NavMesh : AssetHandle::Null();
				AssetManagerBase* manager = scene->GetAssetManager();
				const Ref<NavMeshAsset> navMesh = handle.IsValid() && manager ? manager->GetAsset<NavMeshAsset>(handle) : nullptr;
				nlohmann::json doors = nlohmann::json::array();
				for (const auto [door, component] : scene->GetRegistry().view<NavDoorComponent>().each())
				{
					const Entity entity(door, scene.get());
					const NavDoorReport report = DescribeNavDoor(context, *scene, entity);
					doors.push_back({ { "entity", UUIDToJson(entity.GetUUID()) }, { "name", entity.GetName() }, { "active", scene->IsActiveInHierarchy(entity) },
						{ "open", component.Open }, { "waitDistance", component.GetWaitDistance() },
						{ "polygons", navMesh ? navMesh->CountDoorPolygons(entity.GetUUID()) : 0u }, { "state", NavDoorStateToString(report.State) },
						{ "message", report.Text } });
				}
				return EditorCommandResult::Ok({ { "surfaces", std::move(surfaces) }, { "doors", std::move(doors) }, { "baking", context.GetNavMesh().IsBaking() } });
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register(MayDefer({ "navigation.findPath",
			"A path between two points on the navigation mesh of the scene shown (the edited scene's baked mesh, or the running game's), "
			"as agents walk it: the points where it turns, from the point of the mesh nearest `from` (within 2 m across and 4 m up and "
			"down) to the one nearest `to`. Use it to check that places are reachable without playing. Waits up to 10 s while the mesh "
			"loads. Returns {status: complete, partial (the path ends at the reachable point nearest `to`), noPath (`from` or `to` is "
			"not near the mesh), door ({id, name} of the shut Nav Door that alone keeps a partial path from `to`: the points end in front "
			"of it; null otherwise), points: [[x, y, z]...] (at most 256: a longer path is cut there and is partial), length (meters along the points)}.",
			ObjectSchema({ { "from", Vec3Schema("The start [x, y, z] in the world") }, { "to", Vec3Schema("The destination [x, y, z] in the world") },
				{ "areaMask", IntegerSchema("The areas the path may cross (bit i: area i; default: all)", 0, 0xFFFFFFFFll) } }, { "from", "to" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				std::string error;
				const std::optional<glm::vec3> from = ReadPoint(parameters, "from", error);
				const std::optional<glm::vec3> to = ReadPoint(parameters, "to", error);
				CommandArguments arguments(parameters);
				const uint32_t areaMask = static_cast<uint32_t>(arguments.GetInt("areaMask", 0xFFFFFFFFll, 0, 0xFFFFFFFFll));
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!from || !to)
					return EditorCommandResult::InvalidParameters(std::move(error));
				return RunQuery(context, [from = *from, to = *to, areaMask](const NavMeshQuery& navMesh, Scene& scene)
				{
					std::vector<glm::vec3> points;
					UUID blocking = UUID::Null();
					const NavPathStatus status = navMesh.FindPath(from, to, points, areaMask, &blocking);
					nlohmann::json door = nullptr;
					if (const Entity entity = scene.GetEntityByUUID(blocking))
						door = { { "id", UUIDToJson(blocking) }, { "name", entity.GetName() } };
					nlohmann::json corners = nlohmann::json::array();
					float length = 0.0f;
					for (size_t index = 0; index < points.size(); index++)
					{
						corners.push_back(ToJson(points[index]));
						if (index > 0)
							length += glm::length(points[index] - points[index - 1]);
					}
					return EditorCommandResult::Ok({ { "status", PathStatusToString(status) }, { "door", std::move(door) }, { "points", std::move(corners) }, { "length", length } });
				});
			}, EditorCommandKind::Query }));

		registry.Register(MayDefer({ "navigation.closestPoint",
			"The point of the navigation mesh of the scene shown nearest a position (where an agent could stand), if it is within "
			"maxDistance of it (straight-line distance). Waits up to 10 s while the mesh loads. Returns {found, point: [x, y, z] or null, "
			"distance (meters, or null)}.",
			ObjectSchema({ { "position", Vec3Schema("The position [x, y, z] in the world") },
				{ "maxDistance", NumberRangeSchema("How far to look, in meters (default 2)", 0.01, 1000.0) } }, { "position" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				std::string error;
				const std::optional<glm::vec3> position = ReadPoint(parameters, "position", error);
				if (!position)
					return EditorCommandResult::InvalidParameters(std::move(error));
				float maxDistance = 2.0f;
				if (const auto it = parameters.find("maxDistance"); it != parameters.end())
				{
					if (!it->is_number() || !std::isfinite(it->get<double>()) || it->get<double>() < 0.01 || it->get<double>() > 1000.0)
						return EditorCommandResult::InvalidParameters("Parameter 'maxDistance' must be a number from 0.01 to 1000");
					maxDistance = it->get<float>();
				}
				return RunQuery(context, [position = *position, maxDistance](const NavMeshQuery& navMesh, Scene&)
				{
					const std::optional<glm::vec3> point = navMesh.FindClosestPoint(position, maxDistance);
					if (!point)
						return EditorCommandResult::Ok({ { "found", false }, { "point", nullptr }, { "distance", nullptr } });
					return EditorCommandResult::Ok({ { "found", true }, { "point", ToJson(*point) }, { "distance", glm::length(*point - position) } });
				});
			}, EditorCommandKind::Query }));

		registry.Register({ "navigation.fitDoor",
			"Fits the box of a Nav Door (Size and Offset) to what its entity shows: its mesh, else its colliders, else those of the entities "
			"below it, in the entity's own space (its Scale counts). Make the box as wide as the doorway where the door is narrower, then bake "
			"(navigation.bake). One undo step. Fails when there is nothing to fit to. Returns {size, offset}.",
			ObjectSchema({ { "entity", EntitySchema("The entity with the NavDoor") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				std::string error;
				if (!context.IsPlaying() && !context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				Entity door = arguments.GetEntity(scene, "entity");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!door.HasComponent<NavDoorComponent>())
					return EditorCommandResult::Fail(fmt::format("'{}' has no Nav Door component (component.add NavDoor fits it at once)", door.GetName()));
				SceneEditTransaction transaction(scene, fmt::format("Fit door {}", SceneEdit::QuoteName(door.GetName())), { door.GetUUID() });
				if (!FitNavDoor(scene, door, &error))
					return RollBackEdit(transaction, error, EditorCommandError::Failed);
				door.MarkModified<NavDoorComponent>();
				const NavDoorComponent& component = door.GetComponent<NavDoorComponent>();
				return FinishEdit(context, transaction, { { "size", ToJson(component.Size) }, { "offset", ToJson(component.Offset) } });
			} });

		registry.Register({ "navigation.clear",
			"Lets a NavMesh Surface name no navigation mesh (its NavMesh becomes empty): agents and queries find no path until it is baked "
			"again. The asset's file stays in the project (asset.delete removes it). One undo step when the surface named one; nothing "
			"changes otherwise. Refused while playing and while the scene is being opened. Returns {cleared (whether it named one), "
			"previous (its asset, or null)}.",
			ObjectSchema({ { "entity", EntitySchema("The NavMesh Surface (default: the scene's, the active one of the lowest ID)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				std::string error;
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: navigation.clear changes the edited scene");
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				Scene& scene = *context.GetEditScene();
				CommandArguments arguments(parameters);
				Entity surface = ResolveSurface(scene, arguments, error);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!surface)
					return EditorCommandResult::Fail(std::move(error));
				NavMeshSurfaceComponent& component = surface.GetComponent<NavMeshSurfaceComponent>();
				const AssetHandle previous = component.NavMesh;
				if (!previous.IsValid())
					return EditorCommandResult::Ok({ { "cleared", false }, { "previous", nullptr } });
				SceneEditTransaction transaction(scene, fmt::format("Clear navigation of {}", SceneEdit::QuoteName(surface.GetName())), {});
				transaction.Track(surface.GetUUID());
				component.NavMesh = AssetHandle::Null();
				surface.MarkModified<NavMeshSurfaceComponent>();
				context.UpdatePrefabOverrides(transaction);
				transaction.Commit(context.GetUndoStack());
				return EditorCommandResult::Ok({ { "cleared", true }, { "previous", UUIDToJson(previous) } });
			} });
	}

}
