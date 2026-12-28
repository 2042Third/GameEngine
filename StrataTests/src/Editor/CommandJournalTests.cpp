#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorAutomation.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Network/NetworkTestHelpers.h"
#include "TestHelpers.h"
#include "UI/EditorActions.h"

#include <Strata/Core/Timestep.h>
#include <Strata/Network/RpcClient.h>
#include <Strata/Reflection/PropertyJson.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <future>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// The activity journal (CommandJournal): every command the editor runs, recorded once, with who ran it and how it went.

using namespace Strata;

namespace
{

	constexpr std::chrono::milliseconds c_CallTimeout = std::chrono::milliseconds(10000);

	struct JournalHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		EditorCommandRunner Runner;
		EditorAutomation Automation { Context, Commands, Runner };

		JournalHarness()
		{
			// A command that runs another one, as some commands do.
			Commands.Register({ "test.nested", "Test command that creates an entity through entity.create.", CommandUtils::ObjectSchema({}),
				[this](EditorContext& context, const nlohmann::json&)
				{
					return Commands.Execute(context, "entity.create", { { "name", "Inner" } });
				}, EditorCommandKind::Edit });
		}

		~JournalHarness()
		{
			Runner.CancelAll("The test is over");
			Automation.Stop();
		}

		CommandJournal& Journal() { return Context.GetJournal(); }

		void Frame()
		{
			Context.Update(Timestep(1.0f / 60.0f));
			Runner.Update(Context);
			Automation.Update();
		}

		bool FramesUntil(const std::function<bool()>& condition)
		{
			const auto deadline = std::chrono::steady_clock::now() + c_CallTimeout;
			while (!condition())
			{
				if (std::chrono::steady_clock::now() > deadline)
					return false;
				Frame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return true;
		}

		// The entries of a command, oldest first.
		std::vector<const CommandJournalEntry*> Entries(std::string_view command)
		{
			std::vector<const CommandJournalEntry*> entries;
			for (const CommandJournalEntry& entry : Journal().GetEntries())
			{
				if (entry.Command == command)
					entries.push_back(&entry);
			}
			return entries;
		}

		const CommandJournalEntry& Latest() { return Journal().GetEntries().back(); }
	};

	// The kind of every built-in command (EditorCommandKind): what replays repeat (Edit), leave out as reads (Query) or as
	// the editor's session (Session). A command left unmarked counts as an edit, so these lists make each new command's kind
	// a decision. The three commands of the editor's window (EditorLayer) are checked in Editor.UI.Dialogs.
	constexpr std::string_view c_EditCommands[] = {
		"animation.createController", "animation.setController", "animation.upgradeController",
		"animgraph.addComment", "animgraph.addNode", "animgraph.addState", "animgraph.addTransition", "animgraph.connect", "animgraph.create",
		"animgraph.disconnect", "animgraph.layout", "animgraph.moveNodes", "animgraph.paste", "animgraph.removeNodes", "animgraph.renameBoneMask",
		"animgraph.setBoneMask", "animgraph.setComment", "animgraph.setEntryState", "animgraph.setNodeProperties", "animgraph.setParameters",
		"animgraph.setTransition", "animgraph.startLocomotion", "animgraph.useClip",
		"asset.createFolder", "asset.delete", "asset.deleteFolder", "asset.import", "asset.move", "asset.moveFolder", "asset.place", "asset.reimport",
		"asset.setImportSettings",
		"blender.link", "blender.restore", "blender.sync",
		"clip.addEvent", "clip.create", "clip.derive", "clip.mirror", "clip.moveEvent", "clip.remove", "clip.removeEvent", "clip.rename", "clip.setBody", "clip.setEvents", "clip.setOptions", "clip.setSyncTrack",
		"component.add", "component.remove", "component.set",
		"edit.redo", "edit.undo",
		"editor.batch",
		"entity.array", "entity.create", "entity.delete", "entity.dropToGround", "entity.duplicate", "entity.group", "entity.moveTo", "entity.paste", "entity.rename", "entity.resize", "entity.setActive",
		"entity.setParent",
		"inputActions.setAction", "inputActions.setMap",
		"lighting.addMirror", "lighting.addPlanarReflection", "lighting.addRoomProbe", "lighting.addWater", "lighting.applySkyPreset", "lighting.bakeProbes", "lighting.extractSun", "lighting.fitPlanarReflection", "lighting.fitProbe",
		"lighting.keepHazeOut",
		"lighting.makeAreaLight",
		"physics.connect",
		"material.create", "material.set",
		"navigation.bake", "navigation.clear", "navigation.fitDoor",
		"prefab.apply", "prefab.create", "prefab.edit", "prefab.endEdit", "prefab.instantiate", "prefab.revert", "prefab.unpack",
		"project.rename", "project.save", "project.setCollisionLayers", "project.setExportSettings", "project.setGameInfo", "project.setSettings", "project.setStartScene",
		"scene.loadAdditive", "scene.new", "scene.open", "scene.save", "scene.saveAs", "scene.setSettings", "scene.unloadAdditive",
		"script.add", "script.build", "script.create", "script.init", "script.load", "script.reload", "script.remove", "script.setField", "script.updatePlayer",
		"ui.create",
		"vfx.addEmitter", "vfx.addModule", "vfx.addPreset", "vfx.create", "vfx.removeEmitter", "vfx.removeModule", "vfx.set", "vfx.setParameter",
		"world.cook", "world.create", "world.moveEntities", "world.setLayers",
	};
	constexpr std::string_view c_QueryCommands[] = {
		"animation.debug", "animation.info", "animgraph.info",
		"asset.findReferences", "asset.info", "asset.list", "asset.modelNodes", "asset.stats", "asset.types",
		"audio.state",
		"blender.status",
		"camera.get",
		"clip.analyze", "clip.info",
		"component.get", "component.list",
		"edit.history",
		"editor.activity", "editor.commands", "editor.perf", "editor.recentProjects", "editor.shortcuts", "editor.status", "editor.wait",
		"entity.copy", "entity.find", "entity.get",
		"input.state",
		"log.read",
		"material.get",
		"navigation.closestPoint", "navigation.findPath", "navigation.status",
		"physics.jointState", "physics.stats",
		"play.state",
		"prefab.status",
		"preferences.get",
		"project.exportStatus", "project.info", "project.samples", "project.settings", "project.templates",
		"scene.hierarchy", "scene.info", "scene.loadStatus", "scene.raycast", "scene.recoveryStatus",
		"script.get", "script.list", "script.status", "script.strafe",
		"selection.get",
		"ui.hitTest", "ui.layout",
		"vfx.get", "vfx.stats",
		"viewport.capture", "viewport.comparePathTraced", "viewport.getCursor", "viewport.getHidden", "viewport.getLayout", "viewport.getRulers",
		"viewport.getSettings",
		"world.info", "world.status",
	};
	constexpr std::string_view c_SessionCommands[] = {
		"animation.preview", "animation.record", "animation.setParameter",
		"asset.setBudget",
		"blender.edit", "blender.newClip", "blender.setProgram", "clip.play",
		"camera.focus", "camera.set",
		"editor.activity.export", "editor.quit", "editor.removeRecentProject",
		"graphics.resetPlayerOptions",
		"input.action", "input.click", "input.focus", "input.gamepadAxis", "input.gamepadButton", "input.key", "input.mouseButton", "input.mouseMove",
		"input.releaseAll", "input.scroll", "input.sequence", "input.type",
		"inputActions.resetPlayerBindings",
		"physics.breakJoint", "physics.repairJoint", "physics.setDetailedStats",
		"play.pause", "play.simulate", "play.start", "play.step", "play.stop",
		"prefab.select",
		"preferences.save", "preferences.set",
		"project.cancelExport", "project.close", "project.create", "project.export", "project.open", "project.openSample",
		"scene.recover",
		"script.open", "script.setExternalEditor",
		"selection.box", "selection.set", "selection.similar",
		"vfx.preview",
		"viewport.addRuler", "viewport.clearRulers", "viewport.hide", "viewport.localView", "viewport.lock", "viewport.reveal", "viewport.setCursor",
		"viewport.setLayout", "viewport.setSettings",
		"world.edit", "world.loadCells",
	};
	// Queries whose results show what the editor's session holds (EditorCommandResults::Session): replays never bind IDs
	// from them.
	constexpr std::string_view c_SessionResultCommands[] = {
		"animation.debug", "asset.stats", "audio.state", "blender.edit", "blender.newClip", "blender.status", "camera.get", "edit.history", "editor.activity", "editor.perf", "editor.recentProjects",
		"editor.shortcuts", "editor.status", "input.state",
		"log.read", "navigation.status", "physics.jointState", "physics.stats", "play.state", "preferences.get", "project.exportStatus", "scene.loadStatus", "scene.recoveryStatus", "script.status",
		"selection.box", "selection.get", "selection.similar", "vfx.stats", "viewport.addRuler", "viewport.clearRulers", "viewport.getCursor", "viewport.getHidden",
		"viewport.getLayout", "viewport.getRulers", "viewport.getSettings", "viewport.setCursor", "viewport.setLayout", "world.status",
	};

	// Commands whose handlers may answer later (EditorCommand::MayDefer): editor.batch refuses them, and Debug builds assert
	// when another command defers. A command that starts waiting (a load, a build, a capture, steps of the game) joins it.
	constexpr std::string_view c_DeferringCommands[] = {
		"animation.preview",
		"asset.delete", "asset.deleteFolder", "asset.findReferences", "asset.import", "asset.info", "asset.modelNodes", "asset.move", "asset.moveFolder",
		"asset.place", "asset.reimport", "asset.setImportSettings",
		"blender.edit", "blender.link", "blender.newClip", "blender.restore", "blender.setProgram", "blender.status", "blender.sync",
		"clip.derive", "clip.mirror", "clip.play", "clip.remove", "clip.rename", "clip.setBody",
		"editor.quit", "editor.wait",
		"input.action", "input.click", "input.gamepadAxis", "input.gamepadButton", "input.key", "input.mouseButton", "input.mouseMove", "input.releaseAll",
		"input.scroll", "input.sequence", "input.type",
		"lighting.addMirror", "lighting.addPlanarReflection", "lighting.addRoomProbe", "lighting.addWater", "lighting.bakeProbes", "lighting.extractSun", "lighting.fitPlanarReflection",
		"lighting.keepHazeOut", "lighting.makeAreaLight",
		"material.create", "material.get", "material.set",
		"navigation.bake", "navigation.closestPoint", "navigation.findPath",
		"play.start", "play.step",
		"prefab.edit", "prefab.endEdit",
		"preferences.save",
		"project.close", "project.create", "project.export", "project.open", "project.openSample", "project.save",
		"scene.loadAdditive", "scene.loadStatus", "scene.new", "scene.open", "scene.recover", "scene.recoveryStatus", "scene.save", "scene.saveAs",
		"script.build",
		"selection.box",
		"vfx.addPreset", "vfx.create", "vfx.preview",
		"viewport.capture", "viewport.comparePathTraced",
		"world.cook", "world.create", "world.loadCells", "world.setLayers",
	};

	// Commands besides the Edit ones that answer from the whole asset registry (EditorCommand::WaitsForAssets): while the
	// project's assets are scanned in the background, the registry runs them once the scan ended. A command that moves to
	// another file keeps its flag.
	constexpr std::string_view c_AssetScanCommands[] = {
		"animation.info", "animgraph.info", "asset.findReferences", "asset.info", "asset.list", "blender.edit", "blender.newClip", "clip.analyze", "clip.info", "material.get", "prefab.status",
		"project.export", "scene.recover", "scene.recoveryStatus", "vfx.get", "world.info",
	};

	template<size_t N>
	bool Contains(const std::string_view (&names)[N], std::string_view name)
	{
		return std::find(std::begin(names), std::end(names), name) != std::end(names);
	}

}

TEST_SUITE("Editor.Journal")
{
	TEST_CASE("Every built-in command declares the kind its effect calls for, and which results follow the session")
	{
		EditorCommandRegistry registry;
		size_t listed = 0;
		for (const EditorCommand* command : registry.GetAll())
		{
			CAPTURE(command->Name);
			const bool edit = Contains(c_EditCommands, command->Name);
			const bool query = Contains(c_QueryCommands, command->Name);
			const bool session = Contains(c_SessionCommands, command->Name);
			// A new command goes into the list of its kind (and its kind into its registration).
			REQUIRE(static_cast<int>(edit) + static_cast<int>(query) + static_cast<int>(session) == 1);
			listed++;
			if (edit)
				CHECK(command->Kind == EditorCommandKind::Edit);
			else if (query)
				CHECK(command->Kind == EditorCommandKind::Query);
			else
				CHECK(command->Kind == EditorCommandKind::Session);
			const bool sessionResults = Contains(c_SessionResultCommands, command->Name);
			CHECK(command->Results == (sessionResults ? EditorCommandResults::Session : EditorCommandResults::Content));
			CHECK(command->MayDefer == Contains(c_DeferringCommands, command->Name));
			CHECK(command->WaitsForAssets == Contains(c_AssetScanCommands, command->Name));
		}
		// No list names a command the registry lacks.
		CHECK(listed == std::size(c_EditCommands) + std::size(c_QueryCommands) + std::size(c_SessionCommands));
		for (const std::string_view name : c_DeferringCommands)
			CHECK_MESSAGE(registry.Find(name) != nullptr, name);
		for (const std::string_view name : c_AssetScanCommands)
			CHECK_MESSAGE(registry.Find(name) != nullptr, name);
	}

	TEST_CASE("Commands of every source are recorded once, with their source and the client's name")
	{
		JournalHarness harness;

		// The UI.
		CHECK_FALSE(RunEditorCommand(harness.Context, harness.Commands, "entity.create", { { "name", "FromUI" } }).is_null());
		REQUIRE(harness.Entries("entity.create").size() == 1);
		CHECK(harness.Latest().Source == CommandSource::UI);
		CHECK(harness.Latest().Status == CommandStatus::Succeeded);
		CHECK(harness.Latest().Parameters == nlohmann::json { { "name", "FromUI" } });

		// The runner, for a command script.
		Scope<EditorCommandScript> script = EditorCommandScript::FromJson(nlohmann::json::array({
			{ { "command", "entity.create" }, { "parameters", { { "name", "FromScript" } } } },
			{ { "command", "scene.info" } } }));
		REQUIRE(script);
		REQUIRE(harness.FramesUntil([&]() { return script->Update(harness.Runner, harness.Context, harness.Commands); }));
		CHECK_FALSE(script->HasFailed());
		REQUIRE(harness.Entries("entity.create").size() == 2);
		CHECK(harness.Entries("entity.create")[1]->Source == CommandSource::CommandScript);
		REQUIRE(harness.Entries("scene.info").size() == 1);
		CHECK(harness.Entries("scene.info")[0]->Source == CommandSource::CommandScript);

		// An automation client that named itself in its handshake.
		EditorAutomationSpecification specification;
		specification.AuthToken = Tests::c_TestServerToken;
		specification.PublishSession = false;
		std::string error;
		REQUIRE_MESSAGE(harness.Automation.Start(specification, &error), error);
		RpcClient client;
		REQUIRE_MESSAGE(client.Connect("127.0.0.1", harness.Automation.GetPort(), Tests::c_TestServerToken, std::chrono::milliseconds(5000), "TestAgent"),
			client.GetLastError());
		std::future<RpcResult> call = std::async(std::launch::async, [&client]() { return client.Call("entity.create", { { "name", "FromAgent" } }, c_CallTimeout); });
		REQUIRE(harness.FramesUntil([&call]() { return call.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; }));
		REQUIRE(call.get().IsSuccess());
		REQUIRE(harness.Entries("entity.create").size() == 3);
		CHECK(harness.Entries("entity.create")[2]->Source == CommandSource::Automation);
		CHECK(harness.Entries("entity.create")[2]->Client == "TestAgent");
		// editor.status names who is connected.
		const nlohmann::json clients = harness.Automation.DescribeStatus()["connectedClients"];
		REQUIRE(clients.size() == 1);
		CHECK(clients[0]["name"] == "TestAgent");

		// Code that runs a command directly: the editor itself.
		REQUIRE(harness.Commands.Execute(harness.Context, "scene.info").Success);
		CHECK(harness.Latest().Source == CommandSource::Internal);
		CHECK(harness.Entries("scene.info").size() == 2);
	}

	TEST_CASE("A deferred command is recorded once, when it finishes")
	{
		JournalHarness harness;
		bool done = false;
		REQUIRE(harness.Runner.Run(harness.Context, harness.Commands, "editor.wait", { { "frames", 3 } }, [&done](const EditorCommandResult&) { done = true; },
			CommandOrigin { CommandSource::UI }));
		REQUIRE(harness.Entries("editor.wait").size() == 1);
		CHECK(harness.Entries("editor.wait")[0]->Status == CommandStatus::Pending);
		REQUIRE(harness.FramesUntil([&done]() { return done; }));
		REQUIRE(harness.Entries("editor.wait").size() == 1);
		const CommandJournalEntry& entry = *harness.Entries("editor.wait")[0];
		CHECK(entry.Status == CommandStatus::Succeeded);
		CHECK(entry.Source == CommandSource::UI);
		CHECK(entry.Frames >= 2);
		CHECK(entry.DurationMs > 0.0);

		// One cancelled while pending ends as Cancelled.
		REQUIRE(harness.Runner.Run(harness.Context, harness.Commands, "editor.wait", { { "frames", 100 } }, nullptr));
		harness.Runner.CancelAll("Cancelled by the test");
		CHECK(harness.Latest().Status == CommandStatus::Failed);
		CHECK(harness.Latest().ErrorKind == EditorCommandError::Cancelled);
		// Results polled outside the runner complete their entry too.
		EditorCommandResult result = harness.Commands.Execute(harness.Context, "editor.wait", { { "frames", 2 } });
		REQUIRE(result.IsPending());
		result = Tests::CompleteCommand(harness.Context, std::move(result));
		CHECK(harness.Latest().Status == CommandStatus::Succeeded);
	}

	TEST_CASE("A deferred command's poll runs as that command: what it does is known to be its work")
	{
		JournalHarness harness;
		uint64_t runningDuringPoll = 0;
		harness.Commands.Register(MayDefer({ "test.deferredNested", "Test command whose poll creates an entity through entity.create.", CommandUtils::ObjectSchema({}),
			[&harness, &runningDuringPoll](EditorContext&, const nlohmann::json&)
			{
				return EditorCommandResult::Defer([&harness, &runningDuringPoll](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					runningDuringPoll = context.GetJournal().GetOutermostRunningId();
					return harness.Commands.Execute(context, "entity.create", { { "name", "Inner" } });
				});
			}, EditorCommandKind::Edit }));

		bool done = false;
		REQUIRE(harness.Runner.Run(harness.Context, harness.Commands, "test.deferredNested", nlohmann::json::object(),
			[&done](const EditorCommandResult&) { done = true; }, CommandOrigin { CommandSource::Automation, "Claude Code" }));
		CHECK(harness.Journal().GetOutermostRunningId() == 0); // Between polls nothing runs
		REQUIRE(harness.FramesUntil([&done]() { return done; }));
		const std::vector<const CommandJournalEntry*> outer = harness.Entries("test.deferredNested");
		REQUIRE(outer.size() == 1);
		CHECK(runningDuringPoll == outer[0]->Id);
		CHECK(harness.Journal().GetOutermostRunningId() == 0);
		const CommandJournalEntry& inner = harness.Latest();
		CHECK(inner.Command == "entity.create");
		CHECK(inner.Parent == outer[0]->Id);
		CHECK(inner.Source == CommandSource::Internal);
		CHECK(outer[0]->Status == CommandStatus::Succeeded);
	}

	TEST_CASE("A batch is one entry with its steps as children, and replays as its steps")
	{
		JournalHarness harness;
		const nlohmann::json steps = nlohmann::json::array({
			{ { "command", "entity.create" }, { "parameters", { { "name", "Root" } } }, { "bind", { { "root", "/id" } } } },
			{ { "command", "entity.create" }, { "parameters", { { "name", "Child" }, { "parent", { { "$ref", "root" } } } } } } });
		REQUIRE(harness.Commands.Execute(harness.Context, "editor.batch", { { "steps", steps } }, CommandOrigin { CommandSource::Automation, "agent" }).Success);
		const std::vector<const CommandJournalEntry*> batches = harness.Entries("editor.batch");
		REQUIRE(batches.size() == 1);
		CHECK(batches[0]->Source == CommandSource::Automation);
		CHECK(batches[0]->UndoStep == "Batch of 2 commands");
		const std::vector<const CommandJournalEntry*> creates = harness.Entries("entity.create");
		REQUIRE(creates.size() == 2);
		for (const CommandJournalEntry* create : creates)
		{
			CHECK(create->Parent == batches[0]->Id);
			CHECK(create->Source == CommandSource::Internal);
		}
		// The second step ran with the root's ID in place of its reference.
		CHECK(creates[1]->Parameters["parent"] == UUIDToJson(creates[0]->ResultIds.front().second));

		// The replay repeats the two steps (binding the root for the child), not the batch.
		std::string error;
		const std::optional<ReplayScript> script = harness.Journal().BuildReplayScript(0, &error);
		REQUIRE_MESSAGE(script, error);
		REQUIRE(script->Steps.size() == 2);
		CHECK(script->Steps[0]["command"] == "entity.create");
		CHECK(script->Steps[1]["command"] == "entity.create");
		CHECK(script->Steps[1]["parameters"]["parent"].contains("$ref"));
		CHECK(script->Edits == 2);
	}

	TEST_CASE("Failures carry their kind and message")
	{
		JournalHarness harness;
		CHECK_FALSE(harness.Commands.Execute(harness.Context, "no.such").Success);
		CHECK(harness.Latest().Command == "no.such");
		CHECK(harness.Latest().ErrorKind == EditorCommandError::UnknownCommand);
		CHECK_FALSE(harness.Commands.Execute(harness.Context, "entity.get", { { "entity", 3 } }).Success);
		CHECK(harness.Latest().ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Latest().Error.find("entity") != std::string::npos);
		CHECK_FALSE(harness.Commands.Execute(harness.Context, "edit.undo").Success);
		CHECK(harness.Latest().ErrorKind == EditorCommandError::Failed);
		const nlohmann::json described = CommandJournal::Describe(harness.Latest());
		CHECK(described["status"] == "Failed");
		CHECK(described["error"]["kind"] == "Failed");
		// The summary is the error's first line; a query that succeeded is "done".
		CHECK(described["summary"] == harness.Latest().Error.substr(0, harness.Latest().Error.find('\n')));
		REQUIRE(harness.Commands.Execute(harness.Context, "scene.info").Success);
		CHECK(CommandJournal::Describe(harness.Latest())["summary"] == "done");
	}

	TEST_CASE("Entries name the undo step and the entities a command changed, and commands that run commands")
	{
		JournalHarness harness;
		const std::string a = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "entity.create", { { "name", "A" } })["id"].get<std::string>();
		CHECK(harness.Latest().UndoStep.find("Create") != std::string::npos);
		// Summarized by its undo step, with the entity's name.
		CHECK(CommandJournal::Describe(harness.Latest())["summary"] == harness.Latest().UndoStep);
		CHECK(harness.Latest().UndoStep.find("'A'") != std::string::npos);
		REQUIRE(harness.Latest().Entities.size() == 1);
		CHECK(UUIDToJson(harness.Latest().Entities[0]) == a);
		CHECK(harness.Latest().Kind == EditorCommandKind::Edit);
		REQUIRE(harness.Latest().ResultIds.size() == 1);
		CHECK(harness.Latest().ResultIds[0].first == "/id");

		const std::string b = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "entity.create", { { "name", "B" } })["id"].get<std::string>();
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "component.set",
			{ { "entities", { a, b } }, { "component", "Transform" }, { "values", { { "Translation", { 1, 2, 3 } } } } });
		CHECK(harness.Latest().EntityCount == 2);
		CHECK(harness.Latest().UndoSerial == harness.Context.GetUndoStack().GetLatestSerial());
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.info");
		CHECK(harness.Latest().UndoStep.empty());
		CHECK(harness.Latest().Kind == EditorCommandKind::Query);

		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "test.nested");
		const std::vector<const CommandJournalEntry*> nested = harness.Entries("test.nested");
		REQUIRE(nested.size() == 1);
		const CommandJournalEntry& inner = harness.Latest();
		CHECK(inner.Command == "entity.create");
		CHECK(inner.Parent == nested[0]->Id);
		CHECK(inner.Source == CommandSource::Internal);
	}

	TEST_CASE("Results are kept as summaries: scalars, strings shortened, containers by their size")
	{
		JournalHarness harness;
		const std::string longText = std::string(300, 'a') + "\xC3\xA9";
		nlohmann::json value = {
			{ "id", "4EA8DC383765341F" },
			{ "quoted", "say \"hi\"\\ \n\ttab \x01 \xE2\x9C\x93" },
			{ "long", longText },
			{ "count", 42 },
			{ "negative", -7 },
			{ "big", 18'000'000'000'000'000'000ull },
			{ "ratio", 0.049999997f },
			{ "flag", true },
			{ "nothing", nullptr },
			{ "list", { 1, 2, 3 } },
			{ "one", { 1 } },
			{ "object", { { "a", 1 }, { "b", 2 } } } };
		harness.Commands.Register({ "test.result", "Test command returning a result of every kind.", CommandUtils::ObjectSchema({}),
			[value](EditorContext&, const nlohmann::json&) { return EditorCommandResult::Ok(value); }, EditorCommandKind::Query });
		REQUIRE(harness.Commands.Execute(harness.Context, "test.result").Success);
		const nlohmann::json summary = CommandJournal::Describe(harness.Latest())["result"];
		REQUIRE(summary.is_object());
		CHECK(summary["id"] == "4EA8DC383765341F");
		CHECK(summary["quoted"] == value["quoted"]);
		const std::string shortened = summary["long"].get<std::string>();
		CHECK(shortened.size() < longText.size());
		CHECK(shortened.find(std::to_string(longText.size()) + " bytes") != std::string::npos);
		CHECK(summary["count"] == 42);
		CHECK(summary["negative"] == -7);
		CHECK(summary["big"] == 18'000'000'000'000'000'000ull);
		CHECK(summary["ratio"].get<double>() == static_cast<double>(0.049999997f));
		CHECK(summary["flag"] == true);
		CHECK(summary["nothing"].is_null());
		CHECK(summary["list"] == "[3 items]");
		CHECK(summary["one"] == "[1 item]");
		CHECK(summary["object"] == "{2 keys}");
		REQUIRE(harness.Latest().ResultIds.size() == 1);
		CHECK(harness.Latest().ResultIds[0].first == "/id");

		// At most 32 members, then how many more; results that are not objects are summarized the same way.
		nlohmann::json many = nlohmann::json::object();
		for (int index = 0; index < 40; index++)
			many[fmt::format("m{:02}", index)] = index;
		harness.Commands.Register({ "test.many", "Test command returning 40 members.", CommandUtils::ObjectSchema({}),
			[many](EditorContext&, const nlohmann::json&) { return EditorCommandResult::Ok(many); }, EditorCommandKind::Query });
		REQUIRE(harness.Commands.Execute(harness.Context, "test.many").Success);
		const nlohmann::json capped = CommandJournal::Describe(harness.Latest())["result"];
		CHECK(capped.size() == 33);
		CHECK(capped["..."] == "8 more members");
		harness.Commands.Register({ "test.array", "Test command returning an array.", CommandUtils::ObjectSchema({}),
			[](EditorContext&, const nlohmann::json&) { return EditorCommandResult::Ok(nlohmann::json::array({ 1, 2 })); }, EditorCommandKind::Query });
		REQUIRE(harness.Commands.Execute(harness.Context, "test.array").Success);
		CHECK(CommandJournal::Describe(harness.Latest())["result"] == "[2 items]");
	}

	TEST_CASE("The ring keeps at most 2,000 entries and 8 MB, and shortens huge parameters")
	{
		JournalHarness harness;
		for (size_t index = 0; index < CommandJournal::c_MaxEntries + 100; index++)
			harness.Commands.Execute(harness.Context, "selection.get");
		CHECK(harness.Journal().GetEntries().size() == CommandJournal::c_MaxEntries);
		CHECK(harness.Journal().GetEntries().front().Id == 101);
		CHECK(harness.Journal().GetLatestId() == CommandJournal::c_MaxEntries + 100);

		// Parameters below the limit are kept whole, for replays; the ring drops the oldest to stay within its bytes.
		const std::string large(200 * 1024, 'x');
		for (int index = 0; index < 60; index++)
			harness.Commands.Execute(harness.Context, "entity.find", { { "name", large } });
		CHECK(harness.Journal().GetBytes() <= CommandJournal::c_MaxBytes);
		CHECK(harness.Entries("entity.find").size() < 60);
		CHECK(harness.Latest().Parameters["name"] == large);
		CHECK_FALSE(harness.Latest().ParametersTruncated);

		const std::string huge(CommandJournal::c_MaxParameterBytes + 1024, 'y');
		harness.Commands.Execute(harness.Context, "entity.find", { { "name", huge } });
		CHECK(harness.Latest().ParametersTruncated);
		CHECK(harness.Latest().Parameters["name"].get<std::string>().size() < 2048);
	}

	TEST_CASE("editor.activity returns the entries after a point, filtered by source and command")
	{
		JournalHarness harness;
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.info");
		const nlohmann::json start = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity");
		REQUIRE(start["entries"].size() == 1); // scene.info; not the call itself
		const uint64_t since = harness.Journal().GetLatestId();
		RunEditorCommand(harness.Context, harness.Commands, "entity.create", { { "name", "One" } });
		harness.Commands.Execute(harness.Context, "entity.create", { { "name", "Two" } });
		harness.Commands.Execute(harness.Context, "scene.info");

		nlohmann::json activity = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity", { { "since", since } });
		REQUIRE(activity["entries"].size() == 3); // Not the call itself, which has not finished when it answers
		CHECK(activity["entries"][0]["command"] == "entity.create");
		CHECK(activity["entries"][0]["source"] == "UI");
		CHECK(activity["entries"][0]["undoStep"].get<std::string>().find("Create") != std::string::npos);
		CHECK(activity["more"] == false);

		activity = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity", { { "since", since }, { "source", "UI" } });
		CHECK(activity["entries"].size() == 1);
		activity = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity", { { "since", since }, { "command", "entity." } });
		CHECK(activity["entries"].size() == 2);
		activity = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity", { { "since", since }, { "limit", 2 } });
		CHECK(activity["entries"].size() == 2);
		CHECK(activity["more"] == true);
		CHECK(activity["entries"][1]["id"] == activity["latest"]);

		const EditorCommandResult invalid = harness.Commands.Execute(harness.Context, "editor.activity", { { "source", "Robot" } });
		CHECK(invalid.ErrorKind == EditorCommandError::InvalidParameters);
	}

	TEST_CASE("editor.activity pages newest first with before")
	{
		JournalHarness harness;
		const uint64_t since = harness.Journal().GetLatestId();
		for (int index = 0; index < 7; index++)
			harness.Commands.Execute(harness.Context, "entity.create", { { "name", fmt::format("Entity {}", index) } });
		harness.Commands.Execute(harness.Context, "scene.info");

		// The latest first: scene.info, then the creations from the last back, three at a time.
		nlohmann::json page = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity",
			{ { "since", since }, { "newest", true }, { "limit", 3 } });
		REQUIRE(page["entries"].size() == 3);
		CHECK(page["entries"][0]["command"] == "scene.info");
		CHECK(page["more"] == true);
		std::vector<std::string> names;
		std::vector<uint64_t> ids;
		while (true)
		{
			for (const nlohmann::json& entry : page["entries"])
			{
				ids.push_back(entry["id"].get<uint64_t>());
				if (entry["command"] == "entity.create")
					names.push_back(entry["parameters"]["name"].get<std::string>());
			}
			if (page["more"] == false)
				break;
			CHECK(page["oldest"] == ids.back());
			page = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity",
				{ { "since", since }, { "newest", true }, { "limit", 3 }, { "before", page["oldest"] }, { "command", "entity.create" } });
		}
		CHECK(names == std::vector<std::string> { "Entity 6", "Entity 5", "Entity 4", "Entity 3", "Entity 2", "Entity 1", "Entity 0" });
		CHECK(std::is_sorted(ids.rbegin(), ids.rend()));
		CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());

		// before bounds the oldest-first listing too; nothing below the first entry leaves oldest null.
		const nlohmann::json first = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity",
			{ { "since", since }, { "before", ids[ids.size() - 2] } });
		REQUIRE(first["entries"].size() == 1);
		CHECK(first["entries"][0]["parameters"]["name"] == "Entity 0");
		const nlohmann::json none = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "editor.activity",
			{ { "since", since }, { "newest", true }, { "before", ids.back() } });
		CHECK(none["entries"].empty());
		CHECK(none["oldest"].is_null());
		CHECK(none["more"] == false);
	}
}
