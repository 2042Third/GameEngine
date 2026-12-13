#include "Editor/AssetEdit.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/AssetFileAction.h"
#include "Editor/DocumentSaver.h"
#include "Editor/EditorWorld.h"
#include "Editor/ProjectTemplates.h"
#include "Editor/SceneEdit.h"
#include "Editor/UndoStack.h"
#include "Editor/WorldCellIO.h"
#include "Editor/WorldCook.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Physics/PhysicsSystem.h>
#include <Strata/Physics/PhysicsWorld.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>
#include <Strata/Scene/SceneServices.h>
#include <Strata/World/WorldAsset.h>
#include <Strata/World/WorldComponents.h>
#include <Strata/World/WorldStreamer.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <optional>

// Worlds and the physics that holds them: world.cook, world.info, physics.stats and physics.setDetailedStats.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		constexpr double c_BytesPerMB = 1024.0 * 1024.0;

		// A step whose world document is being saved in the background (world.setLayers, world.cook): it is recorded, and the
		// command answers, once the document is written; a failed write undoes it (moved folders, trashed cells and a set
		// capacity come back, the document already did) and the command fails with the reason.
		struct SavedStep
		{
			uint64_t Save = 0;    // The document's save (AssetEdit::SaveDocument)
			uint64_t Project = 0; // EditorContext::GetProjectGeneration when it was made
			Scope<EditorAction> Step;
			nlohmann::json Answer;
		};

		std::optional<EditorCommandResult> PollSavedStep(EditorContext& context, SavedStep& saved)
		{
			// Closing waits for saves (AfterSaves), so the save ended; the step belonged to the closed project's history.
			if (context.GetProjectGeneration() != saved.Project)
				return EditorCommandResult::Fail("The project was closed before the world's document was written: no undo step was recorded");
			// Statuses of the latest requests are kept, and this runs every frame: an unknown save ended long ago, and its
			// failure (in the log and a notification) is no news here.
			const std::optional<DocumentSaveStatus> status = context.GetDocumentSaver().GetStatus(saved.Save);
			if (status && !status->IsFinished())
				return std::nullopt;
			if (!status || status->State == DocumentSaveState::Done)
			{
				context.GetUndoStack().Record(std::move(saved.Step));
				return EditorCommandResult::Ok(std::move(saved.Answer));
			}
			std::string undoError;
			if (!saved.Step->Undo(&undoError))
				ST_WARN("Taking back a world change whose document could not be written failed: {}", undoError);
			return EditorCommandResult::Fail(fmt::format("The world's document could not be written, so the change was taken back: {}", status->Error));
		}

		EditorCommandResult AnswerOnceSaved(EditorContext& context, uint64_t save, Scope<EditorAction> step, nlohmann::json answer)
		{
			// Polls are copied (std::function): they share the step.
			const Ref<SavedStep> saved = CreateRef<SavedStep>(SavedStep { save, context.GetProjectGeneration(), std::move(step), std::move(answer) });
			if (std::optional<EditorCommandResult> result = PollSavedStep(context, *saved))
				return std::move(*result);
			return EditorCommandResult::Defer([saved](EditorContext& pollContext) { return PollSavedStep(pollContext, *saved); });
		}

		nlohmann::json CellKeyJson(const WorldData& data, const WorldCellKey& key)
		{
			const WorldLayer* layer = data.FindLayer(key.Layer);
			return { { "layer", layer ? nlohmann::json(layer->Name) : nlohmann::json(key.Layer) }, { "x", key.X }, { "z", key.Z } };
		}

		nlohmann::json DescribeStats(const WorldStreamingStats& stats)
		{
			return { { "wanted", stats.CellsWanted }, { "loading", stats.CellsLoading }, { "loaded", stats.CellsLoaded }, { "unloading", stats.CellsUnloading },
				{ "pinned", stats.CellsPinned }, { "failed", stats.CellsFailed } };
		}

		// world.status's answer: null without an open world.
		nlohmann::json DescribeWorldStatus(EditorContext& context, bool listCells, size_t limit)
		{
			const EditorWorld* world = context.GetWorld();
			if (!world)
				return { { "world", nullptr } };
			const WorldStreamer& streamer = world->GetStreamer();
			nlohmann::json cells = DescribeStats(streamer.GetStats());
			cells["dirty"] = world->GetDirtyCells().size();
			nlohmann::json result = {
				{ "world", UUIDToJson(world->GetWorld()) },
				{ "editLayer", world->GetEditLayer() },
				{ "visibleLayers", world->GetVisibleLayers() },
				{ "radiusScale", world->GetRadiusScale() },
				{ "persistentDirty", world->IsPersistentDirty() },
				{ "cells", std::move(cells) } };
			nlohmann::json sources = nlohmann::json::array();
			for (const WorldStreamingSource& source : streamer.GetSources())
				sources.push_back({ { "position", { source.Position.x, source.Position.y, source.Position.z } }, { "forward", { source.Forward.x, source.Forward.y, source.Forward.z } } });
			result["sources"] = std::move(sources);
			if (const Ref<WorldAsset> asset = world->GetWorldAsset())
			{
				result["name"] = asset->GetData().Name;
				if (listCells)
				{
					std::vector<WorldCellState> states;
					streamer.GetCellStates(states);
					nlohmann::json list = nlohmann::json::array();
					for (const WorldCellState& state : states)
					{
						if (state.Status == WorldCellStatus::Unloaded && !state.Wanted && !world->IsCellDirty(state.Scene))
							continue;
						if (list.size() >= limit)
							break;
						nlohmann::json cell = CellKeyJson(asset->GetData(), state.Key);
						cell["state"] = WorldCellStatusToString(state.Status);
						cell["entities"] = state.Entities;
						cell["dirty"] = world->IsCellDirty(state.Scene);
						cell["pinned"] = state.Pinned;
						cell["wanted"] = state.Wanted;
						if (!state.Error.empty())
							cell["error"] = state.Error;
						list.push_back(std::move(cell));
					}
					result["list"] = std::move(list);
				}
			}
			// While playing: the running game's streaming too.
			if (context.IsPlaying())
			{
				if (const IWorldStreaming* streaming = context.GetActiveScene()->GetService<IWorldStreaming>())
					result["playing"] = DescribeStats(streaming->GetStats());
			}
			return result;
		}

		// Cells named by key ({layer, x, z}), in a region ({center, radius} or {min: [x, z], max: [x, z]}) of the given layers;
		// false with the reason for invalid input.
		bool ReadCells(const EditorWorld& world, const nlohmann::json& parameters, std::vector<WorldCellKey>& outCells, std::string& outError)
		{
			const Ref<WorldAsset> asset = world.GetWorldAsset();
			if (!asset)
			{
				outError = "The world is still loading";
				return false;
			}
			const WorldData& data = asset->GetData();
			auto readLayer = [&](const nlohmann::json& value, uint8_t& out) -> bool
			{
				const WorldLayer* layer = value.is_string() ? data.FindLayer(value.get<std::string>()) : nullptr;
				if (!layer && value.is_number_unsigned() && value.get<uint64_t>() <= 255)
					layer = data.FindLayer(static_cast<uint8_t>(value.get<uint64_t>()));
				if (!layer)
				{
					outError = fmt::format("The world has no layer {}", value.dump());
					return false;
				}
				out = layer->ID;
				return true;
			};
			if (const nlohmann::json* cells = JsonUtils::Find(parameters, "cells"))
			{
				for (const nlohmann::json& cell : *cells)
				{
					WorldCellKey key;
					const nlohmann::json* layer = JsonUtils::Find(cell, "layer");
					const nlohmann::json* x = JsonUtils::Find(cell, "x");
					const nlohmann::json* z = JsonUtils::Find(cell, "z");
					if (!layer || !x || !z || !x->is_number_integer() || !z->is_number_integer() || !readLayer(*layer, key.Layer))
					{
						if (outError.empty())
							outError = "cells: each cell is {layer, x, z}";
						return false;
					}
					key.X = static_cast<int32_t>(std::clamp<int64_t>(x->get<int64_t>(), -WorldCellKey::c_MaxCoordinate, WorldCellKey::c_MaxCoordinate));
					key.Z = static_cast<int32_t>(std::clamp<int64_t>(z->get<int64_t>(), -WorldCellKey::c_MaxCoordinate, WorldCellKey::c_MaxCoordinate));
					if (asset->FindCell(key) < 0)
					{
						outError = fmt::format("The world has no cell {}", world.DescribeKey(key));
						return false;
					}
					outCells.push_back(key);
				}
			}
			if (const nlohmann::json* region = JsonUtils::Find(parameters, "region"))
			{
				std::vector<uint8_t> layers;
				if (const nlohmann::json* names = JsonUtils::Find(parameters, "layers"))
				{
					for (const nlohmann::json& name : *names)
					{
						uint8_t layer = 0;
						if (!readLayer(name, layer))
							return false;
						layers.push_back(layer);
					}
				}
				glm::dvec2 minimum(0.0);
				glm::dvec2 maximum(0.0);
				const nlohmann::json* center = JsonUtils::Find(*region, "center");
				const nlohmann::json* radius = JsonUtils::Find(*region, "radius");
				const nlohmann::json* min = JsonUtils::Find(*region, "min");
				const nlohmann::json* max = JsonUtils::Find(*region, "max");
				if (center && radius && center->is_array() && center->size() == 3 && radius->is_number() && radius->get<double>() >= 0.0)
				{
					const double r = radius->get<double>();
					minimum = glm::dvec2((*center)[0].get<double>() - r, (*center)[2].get<double>() - r);
					maximum = glm::dvec2((*center)[0].get<double>() + r, (*center)[2].get<double>() + r);
				}
				else if (min && max && min->is_array() && max->is_array() && min->size() == 2 && max->size() == 2)
				{
					minimum = glm::dvec2((*min)[0].get<double>(), (*min)[1].get<double>());
					maximum = glm::dvec2((*max)[0].get<double>(), (*max)[1].get<double>());
				}
				else
				{
					outError = "region: {center: [x, y, z], radius} or {min: [x, z], max: [x, z]}";
					return false;
				}
				for (const WorldCell& cell : data.Cells)
				{
					if (!layers.empty() && std::find(layers.begin(), layers.end(), cell.Layer) == layers.end())
						continue;
					const WorldCellSquare square = WorldGrid::CellBounds(*data.FindLayer(cell.Layer), data.GridOrigin, cell.X, cell.Z);
					if (square.Max.x >= minimum.x && square.Min.x <= maximum.x && square.Max.y >= minimum.y && square.Min.y <= maximum.y)
						outCells.push_back(cell.GetKey());
				}
			}
			return true;
		}

		nlohmann::json DescribeCells(const EditorWorld& world, const std::vector<WorldCellKey>& keys)
		{
			nlohmann::json cells = nlohmann::json::array();
			const Ref<WorldAsset> asset = world.GetWorldAsset();
			for (const WorldCellKey& key : keys)
			{
				nlohmann::json cell = CellKeyJson(asset->GetData(), key);
				WorldCellState state;
				world.GetStreamer().GetCellState(key, state); // A key the world lacks stays Unloaded with no entities
				cell["state"] = WorldCellStatusToString(state.Status);
				cell["entities"] = state.Entities;
				cells.push_back(std::move(cell));
			}
			return cells;
		}

		// world.create's and world.setLayers' layers: names (with the defaults) or objects {name, cellSize, streamingDistance,
		// enabledByDefault, loadBeforeStart}; IDs follow their order unless an object gives one.
		bool ReadLayers(const nlohmann::json& layers, float cellSize, std::vector<WorldLayer>& outLayers, std::string& outError)
		{
			if (!layers.is_array() || layers.empty())
			{
				outError = "layers: an array of layer names or {name, cellSize, streamingDistance, enabledByDefault, loadBeforeStart}";
				return false;
			}
			uint8_t nextID = 1;
			for (const nlohmann::json& item : layers)
			{
				WorldLayer layer;
				layer.ID = nextID;
				layer.CellSize = cellSize;
				layer.StreamingDistance = 4.0f * cellSize;
				if (item.is_string())
				{
					layer.Name = item.get<std::string>();
				}
				else if (item.is_object())
				{
					layer.Name = JsonUtils::GetString(item, "name");
					layer.ID = static_cast<uint8_t>(std::clamp<int64_t>(JsonUtils::GetInt(item, "id", nextID), 0, 255));
					layer.CellSize = JsonUtils::GetFloat(item, "cellSize", cellSize);
					layer.StreamingDistance = JsonUtils::GetFloat(item, "streamingDistance", 4.0f * layer.CellSize);
					layer.EnabledByDefault = JsonUtils::GetBool(item, "enabledByDefault", true);
					layer.LoadBeforeStart = JsonUtils::GetBool(item, "loadBeforeStart", outLayers.empty());
				}
				else
				{
					outError = "layers: an array of layer names or {name, cellSize, streamingDistance, enabledByDefault, loadBeforeStart}";
					return false;
				}
				if (item.is_string())
					layer.LoadBeforeStart = outLayers.empty(); // The first layer (the terrain) holds the ground a game starts on
				nextID = static_cast<uint8_t>(std::max<int>(nextID, layer.ID) + 1);
				outLayers.push_back(std::move(layer));
			}
			return true;
		}

		// Whether world.cook may set the capacity of the world's persistent scene: it is the edited scene, in edit mode, and not
		// being opened. Checked when the cook starts and again when it ends, as the edited scene may have changed meanwhile.
		bool CanApplyCapacity(const EditorContext& context, AssetHandle persistent)
		{
			return !context.IsPlaying() && context.GetSceneHandle() == persistent && context.CheckSceneEditable();
		}

		nlohmann::json DescribeLayers(const WorldData& data)
		{
			nlohmann::json layers = nlohmann::json::array();
			for (const WorldLayer& layer : data.Layers)
			{
				size_t cells = 0;
				for (const WorldCell& cell : data.Cells)
					cells += cell.Layer == layer.ID ? 1 : 0;
				layers.push_back({ { "id", layer.ID }, { "name", layer.Name }, { "cellSize", layer.CellSize }, { "streamingDistance", layer.StreamingDistance },
					{ "enabledByDefault", layer.EnabledByDefault }, { "loadBeforeStart", layer.LoadBeforeStart }, { "cells", cells } });
			}
			return layers;
		}

	}

	namespace CommandUtils
	{

		nlohmann::json DescribeWorldLoads(const EditorContext& context)
		{
			auto describe = [](const WorldStreamingStats& stats)
			{
				return nlohmann::json { { "cellsWanted", stats.CellsWanted }, { "cellsLoading", stats.CellsLoading }, { "cellsLoaded", stats.CellsLoaded },
					{ "cellsUnloading", stats.CellsUnloading }, { "cellsPinned", stats.CellsPinned }, { "cellsFailed", stats.CellsFailed } };
			};
			nlohmann::json editor = nullptr;
			if (const EditorWorld* world = context.GetWorld())
				editor = describe(world->GetStreamer().GetStats());
			nlohmann::json game = nullptr;
			if (context.IsPlaying())
			{
				if (const IWorldStreaming* streaming = context.GetActiveScene()->GetService<IWorldStreaming>())
					game = describe(streaming->GetStats());
			}
			if (editor.is_null() && game.is_null())
				return nullptr;
			return { { "editor", std::move(editor) }, { "game", std::move(game) } };
		}

		nlohmann::json DescribeWorldSummary(const EditorContext& context)
		{
			const EditorWorld* world = context.GetWorld();
			if (!world)
				return nullptr;
			const WorldStreamingStats stats = world->GetStreamer().GetStats();
			const Ref<WorldAsset> asset = world->GetWorldAsset();
			return { { "name", asset ? nlohmann::json(asset->GetData().Name) : nlohmann::json(nullptr) }, { "cellsLoaded", stats.CellsLoaded },
				{ "cellsLoading", stats.CellsLoading }, { "cellsDirty", world->GetDirtyCells().size() }, { "persistentDirty", world->IsPersistentDirty() } };
		}

		// What the last step did, as the instruments saw it (DeveloperGuide "Physics instruments"). box3d's counters come from
		// every step while detailed statistics are on; otherwise `queried` holds them when the query read them (box3d's last
		// step), and without either they are null.
		nlohmann::json DescribePhysicsStep(const PhysicsStats& stats, const std::optional<PhysicsLibraryCounters>& queried)
		{
			const PhysicsLibraryProfile& profile = stats.LibraryProfile;
			std::optional<PhysicsLibraryCounters> counters = queried;
			if (stats.DetailedStats)
				counters = PhysicsLibraryCounters { stats.IslandCount, stats.ContactCount, stats.AwakeContactCount, stats.RecycledContactCount };
			const auto counter = [&](uint32_t PhysicsLibraryCounters::* field) { return counters ? nlohmann::json((*counters).*field) : nlohmann::json(nullptr); };
			nlohmann::json recycledShare = nullptr;
			if (counters && counters->AwakeContacts > 0)
				recycledShare = std::min(1.0, static_cast<double>(counters->RecycledContacts) / static_cast<double>(counters->AwakeContacts));
			// SyncTime holds the changes, the entities' synchronization, the characters and the checked pairs; ContactTime the
			// events and the pair upkeep.
			const float sync = std::max(stats.SyncTime - stats.ApplyTime - stats.CharacterTime - stats.CheckedPairTime, 0.0f);
			const float pairs = std::max(stats.ContactTime - stats.EventTime, 0.0f);
			return {
				{ "step", {
					{ "ms", stats.LastStepTime },
					{ "libraryMs", stats.LibraryStepTime },
					{ "strataMs", std::max(stats.LastStepTime - stats.LibraryStepTime, 0.0f) },
					{ "parts", { { "apply", stats.ApplyTime }, { "sync", sync }, { "characters", stats.CharacterTime }, { "checkedPairs", stats.CheckedPairTime },
						{ "events", stats.EventTime }, { "writeBack", stats.WriteBackTime }, { "pairs", pairs }, { "instruments", stats.InstrumentTime } } },
					{ "library", { { "pairs", profile.Pairs }, { "collide", profile.Collide }, { "solve", profile.Solve }, { "sensors", profile.Sensors },
						{ "constraints", profile.Constraints }, { "transforms", profile.Transforms }, { "refit", profile.Refit },
						{ "continuous", profile.Continuous }, { "islands", profile.SleepIslands }, { "splitIslands", profile.SplitIslands } } },
					{ "workers", stats.LibraryWorkers },
					{ "totalMs", stats.TotalStepMs },
					{ "totalLibraryMs", stats.TotalLibraryMs } } },
				{ "sleep", { { "awake", stats.ActiveBodyCount }, { "sleeping", stats.SleepingBodyCount }, { "moving", stats.MovingBodyCount },
					{ "islands", counter(&PhysicsLibraryCounters::Islands) } } },
				{ "contacts", {
					{ "total", counter(&PhysicsLibraryCounters::Contacts) },
					{ "awake", counter(&PhysicsLibraryCounters::AwakeContacts) },
					{ "recycled", counter(&PhysicsLibraryCounters::RecycledContacts) },
					{ "recycledShare", recycledShare },
					{ "detailed", stats.DetailedStats },
					{ "tracked", stats.ContactPairCount },
					{ "capacity", stats.MaxContactConstraints },
					{ "peak", stats.LibraryContactPeak },
					{ "roomGrowths", stats.ContactRoomGrowths },
					{ "lastGrowthStepMs", stats.LastContactGrowthStepMs } } },
				{ "settling", { { "maxSpeed", stats.MaxBodySpeed }, { "settling", stats.SettlingBodyCount }, { "restingJitterMm", stats.RestingJitter } } } };
		}

		nlohmann::json DescribePhysicsStats(const Scene* scene, bool detail)
		{
			if (!scene || !scene->IsRunning())
				return { { "running", false } };

			const PhysicsSystem* physics = scene->GetSystem<PhysicsSystem>();
			const PhysicsStats stats = physics ? physics->GetStats() : PhysicsStats();
			const PhysicsCapacityInfo capacity = physics ? physics->GetCapacityInfo() : PhysicsCapacityInfo();
			std::optional<PhysicsLibraryCounters> queried;
			if (detail && physics && physics->GetWorld())
				queried = physics->GetWorld()->ReadLibraryCounters();
			// What is drawn between the last two fixed steps (Scene::SetInterpolation), by role (walks the set: per command).
			const InterpolationStats interpolated = scene->GetInterpolationStats();
			nlohmann::json result = {
				{ "running", true },
				{ "simulating", physics && physics->GetWorld() != nullptr },
				{ "interpolation", {
					{ "enabled", scene->IsInterpolating() },
					{ "stepAlpha", scene->GetStepAlpha() },
					{ "entities", interpolated.Entities },
					{ "blended", interpolated.Blended },
					{ "composed", interpolated.Composed },
					{ "exact", interpolated.Exact } } },
				{ "bodies", {
					{ "total", stats.BodyCount },
					{ "static", stats.StaticBodyCount },
					{ "dynamic", stats.DynamicBodyCount },
					{ "kinematic", stats.KinematicBodyCount },
					{ "active", stats.ActiveBodyCount },
					{ "characters", stats.CharacterControllerCount },
					{ "parked", stats.ParkedBodyCount },
					{ "slotsUsed", capacity.Bodies } } },
				{ "capacity", {
					{ "maxBodies", stats.MaxBodies },
					{ "growthLimit", stats.GrowthLimit },
					{ "maxContactConstraints", stats.MaxContactConstraints },
					{ "reservedMB", static_cast<double>(capacity.ReservedBytes) / c_BytesPerMB } } },
				{ "waitingForSlot", capacity.WaitingForSlot },
				{ "pendingOther", capacity.PendingOther },
				{ "addedLastFrame", capacity.AddedLastUpdate },
				{ "removedLastFrame", capacity.RemovedLastUpdate },
				{ "changeMsLastFrame", stats.ChangeTime },
				{ "preparedSlices", stats.PreparedSlices },
				{ "growths", {
					{ "count", stats.GrowthCount },
					{ "lastMs", stats.LastGrowthMs },
					{ "from", stats.LastGrowthFrom },
					{ "to", stats.LastGrowthTo } } },
				{ "demand", {
					{ "bodies", stats.Demand.Bodies },
					{ "contactConstraints", stats.Demand.ContactConstraints } } },
				{ "lastStepMs", stats.LastStepTime },
				{ "steps", stats.StepCount },
				{ "heldSteps", stats.HeldStepCount },
				{ "waitingForMeshes", stats.WaitingForMeshes },
				{ "joints", {
					{ "total", stats.Joints.Joints },
					{ "active", stats.Joints.Active },
					{ "pending", stats.Joints.Pending },
					{ "broken", stats.Joints.Broken },
					{ "disabled", stats.Joints.Disabled },
					{ "grabs", stats.Joints.Grabs },
					{ "created", stats.Joints.Creations },
					{ "editedInPlace", stats.Joints.InPlaceEdits } } } };
			result.update(DescribePhysicsStep(stats, queried));
			// The tuning the world runs with (DeveloperGuide "Physics simulation") and where it came from.
			if (const PhysicsWorld* world = physics ? physics->GetWorld() : nullptr)
			{
				const PhysicsSettings& settings = world->GetSettings();
				result["settings"] = { { "contactRecycleDistance", settings.ContactRecycleDistance }, { "sleepThreshold", settings.SleepThreshold },
					{ "contactHertz", settings.ContactHertz }, { "effectiveContactHertz", world->GetEffectiveContactHertz(scene->GetFixedTimestep()) },
					{ "contactDampingRatio", settings.ContactDampingRatio },
					{ "contactPushSpeed", settings.ContactPushSpeed }, { "source", PhysicsSimulationSettings::SourceToString(physics->GetSimulationSource()) } };
			}
			else
			{
				result["settings"] = nullptr;
			}
			return result;
		}

	}

	void RegisterWorldCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "world.cook",
			"Measures a world's cells for its index, off the frame: per cell its entities, physics bodies, bounds and the stored bytes it loads, and "
			"the most bodies the persistent scene's streaming sources can keep loaded anywhere (maxBodiesInRadius); writes them into the world "
			"document. Only cells whose files changed since the last cook are read again (cellsRead; cellsReused). Fails, writing nothing, when "
			"cells share entity IDs with each other or with the persistent scene (the error names them) or a cell cannot be read. apply (default "
			"true): also sets the persistent scene's physics capacity (Physics Capacity > Max Bodies) to the recommended one, 1.25 times "
			"maxBodiesInRadius for spawns, when the persistent scene is the edited scene in edit mode when the cook starts and when it ends "
			"(otherwise a warning says it was not set; an explicit apply: true then fails, writing nothing). One undo step, recorded once the "
			"world document is written in the background (it answers then; a write that fails takes the capacity back and fails with the reason). "
			"Saves in flight are waited for, before the cook and before it writes; when the world document was written during the cook (a save listing new cells), "
			"the cook starts again from it. Returns staleBefore (cells measured again), maxBodies (the recommended capacity), "
			"seconds, and warnings: cells beyond the 20 km worlds are supported within, empty cells.",
			ObjectSchema({ { "world", AssetSchema("The world (.stworld): handle or path") },
				{ "apply", BoolSchema("Also set the persistent scene's physics capacity (default true)") } }, { "world" }),
			AfterSaves([](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle world = ResolveAsset(context, arguments, "world", AssetType::World);
				const bool explicitApply = arguments.Has("apply");
				bool apply = arguments.GetBool("apply", true);
				if (!arguments.IsValid())
					return arguments.Fail();
				const auto started = std::chrono::steady_clock::now();
				std::string error;
				// The cook keeps the manager and the cache alive: a project closed during the cook ends it below.
				const Ref<EditorAssetManager> manager = std::static_pointer_cast<EditorAssetManager>(assets->shared_from_this());
				Ref<WorldCook> cook(WorldCook::Start(manager, world, context.GetWorldCookCache(), &error).release());
				if (!cook)
					return EditorCommandResult::Fail(error);
				const uint64_t project = context.GetProjectGeneration();
				const bool persistentOpen = CanApplyCapacity(context, cook->GetCookedData().PersistentScene);
				if (apply && !persistentOpen)
				{
					if (explicitApply)
						return EditorCommandResult::InvalidParameters("apply sets the persistent scene's capacity: open the world's persistent scene (scene.open), "
							"in edit mode, first");
					apply = false;
				}
				Ref<SavedStep> saved; // Once the index is being saved
				return EditorCommandResult::Defer([cook, project, apply, explicitApply, started, saved](EditorContext& pollContext) mutable
					-> std::optional<EditorCommandResult>
				{
					if (saved)
						return PollSavedStep(pollContext, *saved);
					// Another project (or the same one opened again) is not the one the cook read: it stops, writing nothing.
					EditorAssetManager* assets = pollContext.GetAssetManager();
					const bool projectClosed = pollContext.GetProjectGeneration() != project || !assets;
					if (projectClosed)
						cook->Cancel();
					if (!cook->Poll())
						return std::nullopt;
					if (projectClosed)
						return EditorCommandResult::Fail("The project was closed during the cook: nothing was written");
					if (!cook->Succeeded())
						return EditorCommandResult::Fail(cook->GetError());
					const std::optional<AssetMetadata> metadata = assets->GetMetadata(cook->GetWorld());
					if (!metadata)
						return EditorCommandResult::Fail("The world was deleted during the cook");
					// A world's save writes its World document after its cells: the cooked document waits for it. One written
					// during the cook holds what the cook's would undo (the cells a save listed): the cook starts again from it,
					// reading only the cells whose files changed since.
					if (pollContext.HasSavesInFlight())
						return std::nullopt;
					if (!cook->IsSourceCurrent())
					{
						std::string restartError;
						const Ref<EditorAssetManager> manager = std::static_pointer_cast<EditorAssetManager>(assets->shared_from_this());
						cook = Ref<WorldCook>(WorldCook::Start(manager, cook->GetWorld(), pollContext.GetWorldCookCache(), &restartError).release());
						if (!cook)
							return EditorCommandResult::Fail(restartError);
						return std::nullopt;
					}
					// The capacity goes only into the persistent scene, edited in edit mode now: another scene may be open, or a
					// game may run, since the cook started.
					const bool applyNow = apply && CanApplyCapacity(pollContext, cook->GetCookedData().PersistentScene);
					if (explicitApply && apply && !applyNow)
						return EditorCommandResult::Fail("The world's persistent scene is no longer edited in edit mode, so its capacity cannot be set: "
							"nothing was written (open it and cook again)");

					// The fresh index, and with apply the capacity: one undo step.
					std::string writeError;
					std::vector<uint8_t> before;
					if (!AssetEdit::ReadDocument(pollContext, cook->GetWorld(), before, &writeError))
						return EditorCommandResult::Fail(writeError);
					const std::string text = JsonUtils::Dump(WorldAsset::ToDocument(cook->GetCookedData()), 1, '\t') + "\n";
					std::vector<uint8_t> after(text.begin(), text.end());
					Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>(fmt::format("Cook {}", metadata->Name));
					bool recorded = false;
					uint64_t save = 0;
					if (before != after)
					{
						if (!AssetEdit::SaveDocument(pollContext, cook->GetWorld(), after, &writeError, &save))
							return EditorCommandResult::Fail(writeError);
						group->Add(CreateScope<AssetDocumentAction>(pollContext, cook->GetWorld(), metadata->Name, std::move(before), std::move(after)));
						recorded = true;
					}
					const WorldCookReport& report = cook->GetReport();
					bool applied = false;
					if (applyNow)
					{
						Scene& scene = *pollContext.GetEditScene();
						const SceneSettings previous = scene.GetSettings();
						SceneSettings settings = previous;
						settings.PhysicsCapacity.MaxBodies = report.RecommendedMaxBodies;
						if (settings.PhysicsCapacity != previous.PhysicsCapacity)
						{
							scene.GetSettings() = settings;
							group->Add(CreateScope<SceneSettingsAction>(scene, previous, settings));
							recorded = true;
						}
						applied = true;
					}
					std::vector<std::string> warnings = report.Warnings;
					if (!explicitApply && !applyNow)
						warnings.push_back("The persistent scene is not the edited scene in edit mode: its physics capacity was not set (open it and cook again)");
					nlohmann::json answer = {
						{ "world", UUIDToJson(cook->GetWorld()) },
						{ "cells", cook->GetCookedData().Cells.size() },
						{ "staleBefore", report.CellsRead },
						{ "cellsRead", report.CellsRead },
						{ "cellsReused", report.CellsReused },
						{ "persistentBodies", report.Index.PersistentBodies },
						{ "maxBodiesInRadius", report.Index.MaxBodiesInRadius },
						{ "sources", report.SourceCount },
						{ "maxBodies", report.RecommendedMaxBodies },
						{ "recommendedMaxBodies", report.RecommendedMaxBodies },
						{ "reservedMB", static_cast<double>(report.ReservedBytes) / c_BytesPerMB },
						{ "applied", applied },
						{ "seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() },
						{ "warnings", std::move(warnings) } };
					// The index (and the capacity with it) counts once the document is written.
					if (save != 0)
					{
						saved = CreateRef<SavedStep>(SavedStep { save, pollContext.GetProjectGeneration(), std::move(group), std::move(answer) });
						return PollSavedStep(pollContext, *saved);
					}
					if (recorded)
						pollContext.GetUndoStack().Record(std::move(group));
					return EditorCommandResult::Ok(std::move(answer));
				});
			}), EditorCommandKind::Edit }));

		registry.Register(MayDefer({ "world.create",
			"Makes a new world: <path>.stworld and its persistent scene <path>.stscene (the basic3d content, a \"World\" entity with its "
			"WorldComponent; the primary camera streams the cells). Layers default to Terrain, Buildings, Props and Gameplay, each of cellSize "
			"meters with a streaming distance of four cells (the first loads before a game starts); give names, or objects {name, cellSize, "
			"streamingDistance, enabledByDefault, loadBeforeStart}. open (default true) opens it (failing on unsaved changes unless force; a new "
			"history starts, like scene.open; saves in flight are waited for first); without open, one undo step that removes the files. Returns {world, "
			"persistentScene, layers}.",
			ObjectSchema({ { "path", StringSchema("Path relative to the asset directory without extension, e.g. \"Worlds/Island\"") },
				{ "cellSize", NumberSchema("Side of the layers' cells in meters (1-65536, default 64)") },
				{ "layers", { { "type", "array" }, { "description", "Layer names, or {name, cellSize, streamingDistance, enabledByDefault, loadBeforeStart}" } } },
				{ "open", BoolSchema("Open the new world (default true)") },
				{ "force", ForceSchema() } }, { "path" }),
			AfterSaves([](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				std::string path = arguments.GetString("path");
				const bool open = arguments.GetBool("open", true);
				const bool force = arguments.GetBool("force", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				double cellSize = 64.0;
				if (const nlohmann::json* size = JsonUtils::Find(parameters, "cellSize"))
				{
					if (!size->is_number() || size->get<double>() < WorldData::c_MinCellSize || size->get<double>() > WorldData::c_MaxCellSize)
						return EditorCommandResult::InvalidParameters("cellSize: a number of meters from 1 to 65536");
					cellSize = size->get<double>();
				}
				if (path.ends_with(".stworld"))
					path.resize(path.size() - std::string_view(".stworld").size());
				const std::filesystem::path relative = FileSystem::FromUTF8(path);
				if (path.empty() || relative.is_absolute() || path.find("..") != std::string::npos || relative.filename().empty())
					return EditorCommandResult::InvalidParameters("path: a path relative to the asset directory, e.g. \"Worlds/Island\"");
				const std::string worldPath = path + ".stworld";
				const std::string scenePath = path + ".stscene";
				for (const std::string& file : { worldPath, scenePath })
				{
					if (FileSystem::Exists(assets->GetAssetDirectory() / FileSystem::FromUTF8(file)))
						return EditorCommandResult::InvalidParameters(fmt::format("'{}' exists already", file));
				}

				WorldData data;
				data.Name = FileSystem::ToUTF8(relative.filename());
				std::string error;
				const nlohmann::json defaultLayers = { "Terrain", "Buildings", "Props", "Gameplay" };
				if (!ReadLayers(parameters.contains("layers") ? parameters["layers"] : defaultLayers, static_cast<float>(cellSize), data.Layers, error))
					return EditorCommandResult::InvalidParameters(error);
				const AssetHandle worldHandle;
				const AssetHandle sceneHandle;
				data.PersistentScene = sceneHandle;
				if (!data.Validate(&error))
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid world: {}", error));
				if (open)
				{
					if (std::optional<EditorCommandResult> refused = CheckUnsavedChanges(context, force, fmt::format("creating and opening the world '{}'", path), DiscardScope::Scene))
						return std::move(*refused);
				}

				// The persistent scene and the world name each other: both handles are chosen first.
				Scene persistent(data.Name);
				ProjectTemplates::Populate(ProjectTemplates::c_Basic3D, persistent);
				persistent.CreateEntity("World").AddComponent<WorldComponent>().World = worldHandle;
				if (WorldCellIO::CreateDocument(*assets, scenePath, AssetType::Scene, sceneHandle, SceneSerializer::Serialize(persistent), &error) != sceneHandle)
					return EditorCommandResult::Fail(fmt::format("'{}' cannot be written: {}", scenePath, error));
				if (WorldCellIO::CreateDocument(*assets, worldPath, AssetType::World, worldHandle, WorldAsset::ToDocument(data), &error) != worldHandle)
				{
					TrashedAssets trashed;
					assets->MoveToTrash(scenePath, trashed);
					return EditorCommandResult::Fail(fmt::format("'{}' cannot be written: {}", worldPath, error));
				}
				nlohmann::json result = { { "world", UUIDToJson(worldHandle) }, { "persistentScene", UUIDToJson(sceneHandle) }, { "layers", DescribeLayers(data) } };
				if (!open)
				{
					Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>(fmt::format("Create World {}", data.Name));
					group->Add(CreateScope<AssetCreateAction>(*assets, fmt::format("Create {}", scenePath), sceneHandle, scenePath));
					group->Add(CreateScope<AssetCreateAction>(*assets, fmt::format("Create {}", worldPath), worldHandle, worldPath));
					context.GetUndoStack().Record(std::move(group));
					return EditorCommandResult::Ok(std::move(result));
				}
				if (!context.BeginOpenScene(sceneHandle, &error))
					return EditorCommandResult::Fail(error);
				return EditorCommandResult::Defer([result, sceneHandle](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					if (pollContext.IsSceneLoading())
						return std::nullopt;
					if (pollContext.GetSceneHandle() != sceneHandle)
						return EditorCommandResult::Fail("The new world's persistent scene could not be opened (scene.loadStatus says why)");
					return EditorCommandResult::Ok(result);
				});
			}) }));

		registry.Register(MayDefer({ "world.setLayers",
			"Replaces a world's layer list: adds, renames, reorders and retunes layers (streaming distance, enabledByDefault, loadBeforeStart). "
			"Layers are matched to the existing ones by id (objects may give it) or name; a rename moves the layer's cell folder (handles kept). "
			"Removing a layer that has cells, or changing the cell size of one, is refused unless deleteCells moves those cells to the trash "
			"(never cells loaded in the open world: hide the layer first, world.edit visibleLayers). Waits for saves in flight first (they may "
			"write the cells it moves). One undo step, recorded once the world document is written in the background (it answers then; a write "
			"that fails puts the folders and cells back and fails with the reason).",
			ObjectSchema({ { "world", AssetSchema("The world (.stworld): handle or path") },
				{ "layers", { { "type", "array" }, { "description", "Layer names, or {id, name, cellSize, streamingDistance, enabledByDefault, loadBeforeStart}" } } },
				{ "deleteCells", BoolSchema("Move the cells of removed or re-gridded layers to the trash (default false)") } }, { "world", "layers" }),
			AfterSaves([](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "world", AssetType::World);
				const bool deleteCells = arguments.GetBool("deleteCells", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				std::vector<uint8_t> before;
				std::string error;
				if (!AssetEdit::ReadDocument(context, handle, before, &error))
					return EditorCommandResult::Fail(error);
				const Ref<WorldAsset> current = WorldAsset::Deserialize(before, &error);
				if (!current)
					return EditorCommandResult::Fail(fmt::format("The world is invalid: {}", error));
				const WorldData& old = current->GetData();
				const float defaultSize = old.Layers.front().CellSize;

				// Names given alone keep the matching layer's settings and ID.
				nlohmann::json layers = parameters["layers"];
				if (layers.is_array())
				{
					for (nlohmann::json& item : layers)
					{
						if (item.is_string())
						{
							if (const WorldLayer* existing = old.FindLayer(item.get<std::string>()))
								item = { { "id", existing->ID }, { "name", existing->Name }, { "cellSize", existing->CellSize }, { "streamingDistance", existing->StreamingDistance },
									{ "enabledByDefault", existing->EnabledByDefault }, { "loadBeforeStart", existing->LoadBeforeStart } };
						}
						else if (item.is_object() && !item.contains("id"))
						{
							if (const WorldLayer* existing = old.FindLayer(JsonUtils::GetString(item, "name")))
								item["id"] = existing->ID;
						}
					}
				}
				WorldData data = old;
				data.Layers.clear();
				if (!ReadLayers(layers, defaultSize, data.Layers, error))
					return EditorCommandResult::InvalidParameters(error);
				// IDs of new layers not taken by old ones that stay.
				for (WorldLayer& layer : data.Layers)
				{
					const WorldLayer* existing = old.FindLayer(layer.ID);
					const bool matched = existing && std::any_of(layers.begin(), layers.end(), [&](const nlohmann::json& item) { return item.is_object() && JsonUtils::GetInt(item, "id", -1) == layer.ID; });
					if (existing && !matched)
					{
						uint8_t id = 1;
						while (old.FindLayer(id) || std::count_if(data.Layers.begin(), data.Layers.end(), [&](const WorldLayer& other) { return other.ID == id; }) > 0)
							id++;
						layer.ID = id;
					}
				}

				// Cells of removed layers and of layers whose cell size changed.
				std::vector<WorldCell> dropped;
				for (const WorldCell& cell : old.Cells)
				{
					const WorldLayer* oldLayer = old.FindLayer(cell.Layer);
					const WorldLayer* newLayer = data.FindLayer(cell.Layer);
					if (!newLayer || newLayer->CellSize != oldLayer->CellSize)
						dropped.push_back(cell);
				}
				if (!dropped.empty() && !deleteCells)
					return EditorCommandResult::InvalidParameters(fmt::format("{} cells belong to removed or re-gridded layers: keep the layers and their cell sizes, or pass "
						"deleteCells to move those cells to the trash", dropped.size()));
				const EditorWorld* open = context.GetWorld() && context.GetWorld()->GetWorld() == handle ? context.GetWorld() : nullptr;
				for (const WorldCell& cell : dropped)
				{
					if (open && open->GetScene().FindSubSceneBySource(cell.Scene) != 0)
						return EditorCommandResult::InvalidParameters(fmt::format("The cell {} is loaded in the open world: hide its layer first (world.edit visibleLayers)",
							open->DescribeKey(cell.GetKey())));
				}
				std::erase_if(data.Cells, [&](const WorldCell& cell) { return std::any_of(dropped.begin(), dropped.end(), [&](const WorldCell& gone) { return gone.Scene == cell.Scene; }); });
				if (data.Index)
					std::erase_if(data.Index->Cells, [&](const WorldCellSummary& summary) { return !data.FindLayer(summary.Layer) || std::none_of(data.Cells.begin(), data.Cells.end(), [&](const WorldCell& cell) { return cell.GetKey() == summary.GetKey(); }); });
				if (!data.Validate(&error))
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid layers: {}", error));

				// The changes, as one step: cells to the trash, renamed layers' folders, the document.
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(handle);
				const std::filesystem::path worldPath = FileSystem::FromUTF8(metadata->Path);
				const std::string worldFolder = FileSystem::ToUTF8(worldPath.parent_path());
				auto layerFolder = [&](const std::string& layer)
				{
					return fmt::format("{}{}{}/{}", worldFolder, worldFolder.empty() ? "" : "/", FileSystem::ToUTF8(worldPath.stem()), layer);
				};
				Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>(fmt::format("Set the layers of {}", metadata->Name));
				for (const WorldCell& cell : dropped)
				{
					const std::optional<AssetMetadata> cellMetadata = assets->GetMetadata(cell.Scene);
					if (!cellMetadata)
						continue;
					TrashedAssets trashed;
					if (!assets->MoveToTrash(cellMetadata->Path, trashed, &error))
					{
						std::string undoError;
						group->Undo(&undoError);
						return EditorCommandResult::Fail(fmt::format("'{}' cannot be moved to the trash: {}", cellMetadata->Path, error));
					}
					group->Add(CreateScope<AssetTrashAction>(context, *assets, fmt::format("Delete {}", cellMetadata->Path), std::move(trashed), true));
				}
				for (const WorldLayer& layer : data.Layers)
				{
					const WorldLayer* existing = old.FindLayer(layer.ID);
					if (!existing || existing->Name == layer.Name)
						continue;
					const std::string from = layerFolder(existing->Name);
					const std::string to = layerFolder(layer.Name);
					if (!FileSystem::IsDirectory(assets->GetAssetDirectory() / FileSystem::FromUTF8(from)))
						continue;
					if (!assets->MoveFolder(from, to, &error))
					{
						std::string undoError;
						group->Undo(&undoError);
						return EditorCommandResult::Fail(fmt::format("The folder of layer '{}' cannot be renamed: {}", existing->Name, error));
					}
					group->Add(CreateScope<AssetMoveAction>(*assets, fmt::format("Rename {}", from), UUID::Null(), from, to));
				}
				const std::string text = JsonUtils::Dump(WorldAsset::ToDocument(data), 1, '\t') + "\n";
				std::vector<uint8_t> after(text.begin(), text.end());
				uint64_t save = 0;
				if (!AssetEdit::SaveDocument(context, handle, after, &error, &save))
				{
					std::string undoError;
					group->Undo(&undoError);
					return EditorCommandResult::Fail(error);
				}
				group->Add(CreateScope<AssetDocumentAction>(context, handle, metadata->Name, std::move(before), std::move(after)));
				// The folders and cells moved with the document: the step counts once the document is written.
				return AnswerOnceSaved(context, save, std::move(group),
					{ { "world", UUIDToJson(handle) }, { "layers", DescribeLayers(data) }, { "deletedCells", dropped.size() } });
			}) }));

		registry.Register({ "world.status",
			"The world the editor edits (null when the edited scene is no world's persistent scene): its edit layer, visible layers and "
			"radius scale (world.edit), the source (the editor camera), its cells' counts (wanted, loading, loaded, unloading, pinned, failed, "
			"dirty: changed since saved) and whether the persistent scene is dirty; with cells: true, the cells that are not plain unloaded ones, at "
			"most limit (state, entities, dirty, pinned, wanted, error). While playing, playing has the running game's streaming counts.",
			ObjectSchema({ { "cells", BoolSchema("List the cells (default false)") }, { "limit", IntegerSchema("Most cells listed (default 1000)", 1, 100000) } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool cells = arguments.GetBool("cells", false);
				const int64_t limit = arguments.GetInt("limit", 1000, 1, 100000);
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditorCommandResult::Ok(DescribeWorldStatus(context, cells, static_cast<size_t>(limit)));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "world.edit",
			"How the editor edits the open world, for the session: editLayer, the layer new top-level entities go into (a layer's name, or "
			"\"Persistent\" for the persistent scene, the default); visibleLayers, the layers it streams (empty: all); radiusScale, a factor of "
			"every layer's streaming distance around the editor camera (0.1-10, default 1). Returns world.status.",
			ObjectSchema({ { "editLayer", StringSchema("A layer's name or \"Persistent\"") },
				{ "visibleLayers", { { "type", "array" }, { "items", { { "type", "string" } } }, { "description", "Layer names (empty: all)" } } },
				{ "radiusScale", NumberSchema("Factor of the layers' streaming distances (0.1-10)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorWorld* world = context.GetWorld();
				if (!world)
					return EditorCommandResult::Fail("The edited scene is no world's persistent scene (scene.open one, or world.create)");
				CommandArguments arguments(parameters);
				const std::string editLayer = arguments.GetString("editLayer", world->GetEditLayer());
				if (!arguments.IsValid())
					return arguments.Fail();
				std::optional<std::vector<std::string>> visible;
				if (const nlohmann::json* layers = JsonUtils::Find(parameters, "visibleLayers"))
				{
					if (!layers->is_array())
						return EditorCommandResult::InvalidParameters("visibleLayers: an array of layer names");
					visible.emplace();
					for (const nlohmann::json& layer : *layers)
					{
						if (!layer.is_string())
							return EditorCommandResult::InvalidParameters("visibleLayers: an array of layer names");
						visible->push_back(layer.get<std::string>());
					}
				}
				std::optional<float> radiusScale;
				if (const nlohmann::json* scale = JsonUtils::Find(parameters, "radiusScale"))
				{
					if (!scale->is_number() || scale->get<double>() < 0.1 || scale->get<double>() > 10.0)
						return EditorCommandResult::InvalidParameters("radiusScale: a number from 0.1 to 10");
					radiusScale = scale->get<float>();
				}
				// Checked before anything changes.
				const Ref<WorldAsset> asset = world->GetWorldAsset();
				if ((editLayer != EditorWorld::c_PersistentLayer || visible) && !asset)
					return EditorCommandResult::Fail("The world is still loading; try again in a moment");
				if (editLayer != EditorWorld::c_PersistentLayer && !asset->GetData().FindLayer(editLayer))
					return EditorCommandResult::InvalidParameters(fmt::format("The world has no layer '{}'", editLayer));
				if (visible)
				{
					for (const std::string& layer : *visible)
					{
						if (!asset->GetData().FindLayer(layer))
							return EditorCommandResult::InvalidParameters(fmt::format("The world has no layer '{}'", layer));
					}
				}
				world->SetEditLayer(editLayer);
				if (visible)
					world->SetVisibleLayers(std::move(*visible));
				if (radiusScale)
					world->SetRadiusScale(*radiusScale);
				return EditorCommandResult::Ok(DescribeWorldStatus(context, false, 0));
			}, EditorCommandKind::Session });

		registry.Register(MayDefer({ "world.loadCells",
			"Loads cells of the open world and keeps them (pinned) until unpinned: cells by key ([{layer, x, z}], layer by name or ID) or in a "
			"region ({center: [x, y, z], radius} or {min: [x, z], max: [x, z]}, of the given layers or all). pin (default true): false loads them "
			"without keeping them (they go when the camera leaves). unpin: cells to let go; unpinAll: let every pinned cell go. wait: answer once "
			"the cells are loaded (or failed). Returns {cells: [{layer, x, z, state, entities}]}.",
			ObjectSchema({ { "cells", { { "type", "array" }, { "description", "Cells: [{layer, x, z}]" } } },
				{ "region", AnyObjectSchema("{center: [x, y, z], radius} or {min: [x, z], max: [x, z]}") },
				{ "layers", { { "type", "array" }, { "items", { { "type", "string" } } }, { "description", "The region's layers (default: all)" } } },
				{ "pin", BoolSchema("Keep the cells loaded (default true)") },
				{ "unpin", { { "type", "array" }, { "description", "Cells to let go: [{layer, x, z}]" } } },
				{ "unpinAll", BoolSchema("Let every pinned cell go") },
				{ "wait", BoolSchema("Answer once the cells are loaded") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorWorld* world = context.GetWorld();
				if (!world)
					return EditorCommandResult::Fail("The edited scene is no world's persistent scene (scene.open one, or world.create)");
				CommandArguments arguments(parameters);
				const bool pin = arguments.GetBool("pin", true);
				const bool unpinAll = arguments.GetBool("unpinAll", false);
				const bool wait = arguments.GetBool("wait", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				std::vector<WorldCellKey> cells;
				std::vector<WorldCellKey> unpinned;
				std::string error;
				if (!ReadCells(*world, parameters, cells, error))
					return EditorCommandResult::InvalidParameters(error);
				if (const nlohmann::json* unpin = JsonUtils::Find(parameters, "unpin"))
				{
					if (!ReadCells(*world, { { "cells", *unpin } }, unpinned, error))
						return EditorCommandResult::InvalidParameters(error);
				}
				if (unpinAll)
					world->UnpinAllCells();
				for (const WorldCellKey& key : unpinned)
					world->UnpinCell(key);
				// Loaded through a pin either way; without pin, the pin goes once they are in.
				for (const WorldCellKey& key : cells)
					world->PinCell(key);
				if (!wait && pin)
					return EditorCommandResult::Ok({ { "cells", DescribeCells(*world, cells) } });
				return EditorCommandResult::Defer([cells, pin, scene = world->GetWorld()](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					EditorWorld* current = pollContext.GetWorld();
					if (!current || current->GetWorld() != scene)
						return EditorCommandResult::Fail("The world was closed before its cells were in");
					// One lookup per cell, allocating nothing, every frame until they are in.
					for (const WorldCellKey& key : cells)
					{
						const WorldCellStatus status = current->GetStreamer().GetCellStatus(key);
						if (status != WorldCellStatus::Loaded && status != WorldCellStatus::Failed)
							return std::nullopt;
					}
					if (!pin)
					{
						for (const WorldCellKey& key : cells)
							current->UnpinCell(key);
					}
					return EditorCommandResult::Ok({ { "cells", DescribeCells(*current, cells) } });
				});
			}, EditorCommandKind::Session }));

		registry.Register({ "world.moveEntities",
			"Moves top-level entities of the open world into the cell of a layer at their positions (made when it does not exist yet, "
			"written at the next save), or into the persistent scene with layer \"Persistent\". Their descendants go with them. One undo "
			"step. Fails, changing nothing, for a child entity, an unknown layer or a target cell that is not loaded yet (it is loading then: "
			"try again once it is in).",
			ObjectSchema({ { "entities", EntityArraySchema("Top-level entities to move") },
				{ "layer", StringSchema("A layer's name, or \"Persistent\"") } }, { "entities", "layer" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorWorld* world = context.GetWorld();
				if (!world)
					return EditorCommandResult::Fail("The edited scene is no world's persistent scene (scene.open one, or world.create)");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(error);
				CommandArguments arguments(parameters);
				Scene& scene = *context.GetEditScene();
				const std::vector<Entity> entities = arguments.GetEntities(scene, "entities");
				const std::string layer = arguments.GetString("layer");
				if (!arguments.IsValid())
					return arguments.Fail();
				std::vector<UUID> ids;
				for (const Entity& entity : entities)
					ids.push_back(entity.GetUUID());
				SceneEditTransaction transaction(scene, fmt::format("Move {} to {}", SceneEdit::DescribeEntities(entities), layer), ids);
				if (!world->MoveEntities(entities, layer, &error))
				{
					transaction.Rollback();
					return EditorCommandResult::InvalidParameters(error);
				}
				context.CommitEdit(transaction);
				nlohmann::json moved = nlohmann::json::array();
				for (const Entity& entity : entities)
					moved.push_back(UUIDToJson(entity.GetUUID()));
				return EditorCommandResult::Ok({ { "entities", std::move(moved) }, { "layer", layer } });
			} });

		registry.Register({ "world.info",
			"Describes a world: its name, persistent scene and grid origin, its layers (id, name, cell size and streaming distance in meters, "
			"whether they stream by default and load before a game starts, their cells), its cells, and its index (cooked: whether it has one; "
			"staleCells: cells changed since it was made, which world.cook measures again; maxBodiesInRadius, persistentBodies and the recommended "
			"physics capacity). Distant cells are not loaded at all (no low-detail stand-ins): a game sets fog or far planes to match the layers' "
			"streaming distances.",
			ObjectSchema({ { "world", AssetSchema("The world (.stworld): handle or path") } }, { "world" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "world", AssetType::World);
				if (!arguments.IsValid())
					return arguments.Fail();
				// As it is being saved (world.setLayers, world.cook and their undo save it in the background), not the older file.
				std::vector<uint8_t> bytes;
				std::string error;
				if (!AssetEdit::ReadDocument(context, handle, bytes, &error))
					return EditorCommandResult::Fail(fmt::format("The world cannot be read: {}", error));
				const Ref<WorldAsset> world = WorldAsset::Deserialize(bytes, &error);
				if (!world)
					return EditorCommandResult::Fail(fmt::format("The world is invalid: {}", error));
				const WorldData& data = world->GetData();
				nlohmann::json index = { { "cooked", data.Index.has_value() } };
				if (data.Index)
				{
					size_t stale = 0;
					for (const WorldCell& cell : data.Cells)
					{
						const WorldCellSummary* summary = world->FindSummary(cell.GetKey());
						stale += !summary || summary->Stamp != fmt::format("{:016X}", assets->GetContentStamp(cell.Scene)) ? 1 : 0;
					}
					index["staleCells"] = stale;
					index["maxBodiesInRadius"] = data.Index->MaxBodiesInRadius;
					index["persistentBodies"] = data.Index->PersistentBodies;
					index["recommendedMaxBodies"] = data.Index->GetRecommendedMaxBodies();
				}
				return EditorCommandResult::Ok({
					{ "world", UUIDToJson(handle) },
					{ "name", data.Name },
					{ "persistentScene", data.PersistentScene.IsValid() ? UUIDToJson(data.PersistentScene) : nlohmann::json(nullptr) },
					{ "gridOrigin", { data.GridOrigin.x, data.GridOrigin.y } },
					{ "layers", DescribeLayers(data) },
					{ "cells", data.Cells.size() },
					{ "index", std::move(index) } });
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });

		registry.Register({ "physics.stats",
			"The physics of the running game (play or simulate): bodies in the simulation (total, static, dynamic, kinematic, awake, character "
			"controllers; parked: static bodies out of it that collide with nothing until box3d drops them a second later) and the bodies in use, "
			"the world's room (maxBodies: as it grew; growthLimit: the most it may hold; maxContactConstraints) "
			"and the memory it takes (reservedMB), bodies waiting at the growth limit (waitingForSlot: below it no body waits) and waiting for "
			"other reasons (meshes loading, degenerate transforms), the bodies built and destroyed and the milliseconds spent on it in the last "
			"frame, the slices a switched-to scene's bodies were built in while it loaded (preparedSlices; 0 when they were built as the scene "
			"started), the world's growths past its room (count, the last one's milliseconds and room), what the world needed beyond the room it "
			"was created with (demand: the scene's next world reserves it), the last step's milliseconds, the steps run, the steps held while "
			"mesh colliders wait for their meshes, and whether the last step was held. joints: the entities with a joint component (total; "
			"active, pending: waiting for their bodies or invalid, broken, disabled), the bodies held by grabs, the box3d joints made since the "
			"world was created (created: rebuilt bodies make theirs again) and the component edits applied to a joint in place "
			"(editedInPlace). What the last step did: step (ms; libraryMs, box3d's own "
			"part; strataMs, Strata's, in parts apply, sync, characters, checkedPairs, events, writeBack, pairs and instruments; library: box3d's "
			"stages pairs, collide, solve and sensors, which add up to libraryMs, and the parts of solve constraints, transforms, refit, continuous "
			"and islands, besides splitIslands; workers: box3d's; totalMs and totalLibraryMs since the running scene's physics world was created: "
			"difference two reads of one world, as a scene switch or a restart makes a new world and starts them from 0), sleep "
			"(awake, sleeping and moving bodies, islands), contacts (total, awake and recycled: box3d's reuse of resting contacts without new "
			"collision work, and recycledShare of the awake ones; tracked: touching entity pairs someone listens to; capacity; peak: the most "
			"contacts box3d held; roomGrowths: box3d steps whose new contacts grew its contact storage while playing, counted after the step that "
			"follows; lastGrowthStepMs: the library time of the last of them) and settling (maxSpeed of the moving bodies in m/s; settling: those "
			"faster than the sleep threshold; restingJitterMm: how far the others still move in a step). box3d's counters (islands; contacts "
			"total, awake and recycled) are read every step only while detailed statistics are on (physics.setDetailedStats, the perf lab, a "
			"game run with a perf log; contacts.detailed: the last step read them); otherwise detail: true reads them once for this answer "
			"(box3d's last step) and changes nothing, and without it they are null. settings: the tuning the world runs with "
			"(contactRecycleDistance in meters, sleepThreshold in m/s, contactHertz; effectiveContactHertz: what box3d uses, at most an eighth "
			"of its substep rate, 30 at 60 fixed steps per second; contactDampingRatio, contactPushSpeed) and its source (project: the project's "
			"Physics.Simulation section, which project.setSettings changes while the game runs, from its next fixed step; defaults); null "
			"without a world. interpolation: what is drawn between the last two fixed steps (enabled, stepAlpha: how far between their poses "
			"this frame draws; entities; blended: moved by the steps, composed: carried by what moved, exact: drawn where it is). {running: "
			"false} while editing; simulating is false while a running scene has no physics components.",
			ObjectSchema({ { "detail", BoolSchema("Read box3d's island and contact counters for this answer when they are not read every step "
				"(default false)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool detail = arguments.GetBool("detail", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				const Ref<Scene>& scene = context.GetActiveScene();
				return EditorCommandResult::Ok(DescribePhysicsStats(context.IsPlaying() ? scene.get() : nullptr, detail));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "physics.setDetailedStats",
			"Turns box3d's counters (islands; contacts total, awake and recycled) on or off for every step of the running game (play or "
			"simulate), where physics.stats {detail: true} reads them once: while on, physics.stats reports them after each step "
			"(contacts.detailed is true from the next step on) and the Streaming panel's Physics section shows the share of the awake "
			"contacts box3d recycled. box3d counts them together with its memory, about 0.1 ms a step at 70,000 bodies, so they are off "
			"by default. Holds for the running scene until play stops; a scene the game switches to starts without them. Fails while "
			"editing and when the running scene has no physics. Returns enabled.",
			ObjectSchema({ { "enabled", BoolSchema("Read box3d's counters after every step (true) or no longer (false)") } }, { "enabled" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				if (!arguments.Has("enabled"))
					arguments.SetError("Parameter 'enabled' is required");
				const bool enabled = arguments.GetBool("enabled", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				const Ref<Scene>& scene = context.GetActiveScene();
				IPhysicsDiagnostics* diagnostics = context.IsPlaying() && scene && scene->IsRunning() ? scene->GetService<IPhysicsDiagnostics>() : nullptr;
				if (!diagnostics)
					return EditorCommandResult::Fail("No running game with physics: play.start first");
				diagnostics->SetDetailedStats(enabled);
				return EditorCommandResult::Ok({ { "enabled", diagnostics->IsDetailedStats() } });
			}, EditorCommandKind::Session });
	}

}
