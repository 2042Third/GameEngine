#include "UI/EditorActions.h"

#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/HierarchyView.h"
#include "Editor/PropertyEdit.h"
#include "Editor/TransformEdit.h"
#include "Editor/UndoStack.h"
#include "Editor/ViewportSelection.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Assert.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneHierarchy.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Strata
{

	nlohmann::json RunEditorCommand(EditorContext& context, const EditorCommandRegistry& commands, std::string_view name, const nlohmann::json& parameters)
	{
		// What would wait for the asset scan cannot run from here (it finishes at once or not at: the person tries again).
		if (const std::optional<std::string> waiting = commands.DescribeAssetScanWait(context, name))
		{
			const EditorCommandResult refused = EditorCommandResult::Fail(fmt::format("Not yet: {}", *waiting));
			NotifyCommandOutcome(context.GetNotifications(), name, refused);
			ST_WARN("{}: {}", name, refused.Error);
			return nullptr;
		}
		EditorCommandResult result = commands.Execute(context, name, parameters, CommandOrigin { CommandSource::UI });
		NotifyCommandOutcome(context.GetNotifications(), name, result);
		if (result.IsPending())
		{
			// UI actions run commands that finish at once; commands that take frames go through EditorCommandRunner.
			ST_ASSERT(false, "{} finishes over several frames: run it through the EditorCommandRunner", name);
			ST_ERROR("{} finishes over several frames and cannot be run from here", name);
			return nullptr;
		}
		if (!result.Success)
		{
			ST_ERROR("{}: {}", name, result.Error);
			return nullptr;
		}
		if (result.Value.is_object() && result.Value.contains("warning"))
			ST_WARN("{}: {}", name, result.Value["warning"].get<std::string>());
		return result.Value;
	}

	void RunEditorCommandDeferred(EditorCommandRunner& runner, EditorContext& context, const EditorCommandRegistry& commands, std::string_view name,
		const nlohmann::json& parameters)
	{
		runner.Run(context, commands, name, parameters, [name = std::string(name)](const EditorCommandResult& result)
		{
			if (!result.Success && result.ErrorKind != EditorCommandError::Cancelled)
				ST_ERROR("{}: {}", name, result.Error);
		}, CommandOrigin { CommandSource::UI });
	}

	std::string StartEditorCommand(EditorCommandRunner& runner, EditorContext& context, const EditorCommandRegistry& commands, std::string_view name,
		const nlohmann::json& parameters)
	{
		// The completion runs inside Run when the command finishes at once, else in a later frame: it keeps what it shares.
		struct Outcome
		{
			bool Pending = false;
			std::string Error;
		};
		const Ref<Outcome> outcome = CreateRef<Outcome>();
		outcome->Pending = runner.Run(context, commands, name, parameters, [outcome, name = std::string(name)](const EditorCommandResult& result)
		{
			if (result.Success || result.ErrorKind == EditorCommandError::Cancelled)
				return;
			if (outcome->Pending)
				ST_ERROR("{}: {}", name, result.Error);
			else
				outcome->Error = result.Error;
		}, CommandOrigin { CommandSource::UI });
		return outcome->Error;
	}

	std::string FormatAssetScan(const AssetScanProgress& progress)
	{
		if (progress.Phase == AssetScanPhase::Walking || progress.Total == 0)
			return fmt::format("Scanning {} files found", StringUtils::FormatThousands(progress.Done));
		return fmt::format("Scanning {} / {}", StringUtils::FormatThousands(progress.Done), StringUtils::FormatThousands(progress.Total));
	}

	std::string DescribeOpeningScene(const EditorContext& context)
	{
		const EditorSceneLoadStatus& status = context.GetSceneLoadStatus();
		if (const EditorAssetManager* assets = context.GetAssetManager())
		{
			if (const std::optional<AssetMetadata> metadata = assets->GetMetadata(status.Scene))
				return metadata->Path.empty() ? metadata->Name : metadata->Path;
		}
		// Not registered yet: the project's start scene waits for the asset scan.
		return status.StartScene ? std::string("the start scene") : status.Scene.ToString();
	}

	const char* GetPlayBannerText(const EditorContext& context)
	{
		return context.IsPaused() ? "Paused: scene changes are discarded when play stops, asset edits stay"
			: "Playing: scene changes are discarded when play stops, asset edits stay";
	}

	bool DrawSceneLoadBanner(const char* id, const EditorContext& context)
	{
		if (!context.IsSceneLoading() || context.IsPlaying())
			return false;
		const std::string name = DescribeOpeningScene(context);
		UI::Banner(id, Icons::LoaderCircle, fmt::format("Opening {}: the scene shown is read-only until it replaces it", name), UI::GetThemeColors().Info);
		ImGui::Spacing();
		return true;
	}

	namespace EditorActions
	{

		namespace
		{

			// The selected entities without those below another selected one, in hierarchy order: what moves, copies and
			// duplicates as a whole.
			nlohmann::json GetTopmostSelection(const EditorContext& context)
			{
				nlohmann::json ids = nlohmann::json::array();
				for (const UUID id : HierarchyView::GetTopmostInHierarchyOrder(*context.GetActiveScene(), context.GetSelection()))
					ids.push_back(UUIDToJson(id));
				return ids;
			}

			nlohmann::json ToJson(std::span<const UUID> entities)
			{
				nlohmann::json ids = nlohmann::json::array();
				for (const UUID id : entities)
					ids.push_back(UUIDToJson(id));
				return ids;
			}

			// The clipboard's text as a JSON document with a "Strata" header of the given format.
			std::optional<nlohmann::json> ReadClipboard(std::string_view format)
			{
				const char* text = ImGui::GetClipboardText();
				if (!text || !*text)
					return std::nullopt;
				std::optional<nlohmann::json> document = JsonUtils::Parse(text);
				if (!document || !document->is_object())
					return std::nullopt;
				const nlohmann::json* header = JsonUtils::Find(*document, "Strata");
				const nlohmann::json* found = header ? JsonUtils::Find(*header, "Format") : nullptr;
				if (!found || !found->is_string() || found->get<std::string>() != format)
					return std::nullopt;
				return document;
			}

			// The values of properties component.set can set (component.get's also holds read-only ones, such as a prefab
			// link's, which pasting would only make fail).
			nlohmann::json GetSettableValues(const ComponentInfo& component, const nlohmann::json& values)
			{
				nlohmann::json settable = nlohmann::json::object();
				if (!values.is_object())
					return settable;
				for (const auto& [name, value] : values.items())
				{
					const PropertyInfo* property = component.FindProperty(name);
					if (property && IsSettableProperty(*property))
						settable[name] = value;
				}
				return settable;
			}

			// Selects the entities a command returned ("entities"): false, the selection unchanged, when it returned none.
			bool SelectReturned(EditorContext& context, const nlohmann::json& result)
			{
				if (!result.is_object())
					return false;
				const nlohmann::json* entities = JsonUtils::Find(result, "entities");
				if (!entities || !entities->is_array())
					return false;
				std::vector<UUID> selection;
				for (const nlohmann::json& id : *entities)
				{
					if (const std::optional<UUID> uuid = UUIDFromJson(id))
						selection.push_back(*uuid);
				}
				if (selection.empty())
					return false;
				context.SetSelection(std::move(selection));
				return true;
			}

		}

		void DeleteSelection(EditorContext& context, const EditorCommandRegistry& commands)
		{
			if (context.GetSelection().empty())
				return;
			nlohmann::json ids = nlohmann::json::array();
			for (const UUID id : context.GetSelection())
				ids.push_back(UUIDToJson(id));
			RunEditorCommand(context, commands, "entity.delete", { { "entities", std::move(ids) } });
		}

		bool DuplicateSelection(EditorContext& context, const EditorCommandRegistry& commands)
		{
			nlohmann::json entities = GetTopmostSelection(context);
			if (entities.empty())
				return false;
			return SelectReturned(context, RunEditorCommand(context, commands, "entity.duplicate", { { "entities", std::move(entities) } }));
		}

		void RecordRepeat(EditorContext& context, const TransformDelta& delta, TransformPivot pivot)
		{
			const UndoStack& undo = context.GetUndoStack();
			context.GetViewport().SetRepeat({ delta, pivot, undo.GetLatestSerial(), undo.GetRecordCount() });
		}

		bool RepeatLast(EditorContext& context, const EditorCommandRegistry& commands)
		{
			EditorViewport& viewport = context.GetViewport();
			UndoStack& undo = context.GetUndoStack();
			auto tell = [&context](std::string message)
			{
				EditorNotification notification;
				notification.Level = NotificationLevel::Info;
				notification.Title = "Nothing repeated";
				notification.Message = std::move(message);
				context.GetNotifications().Post(std::move(notification));
			};
			// Only right after the duplicate and move it repeats (or its last repeat): any edit, undo or redo since ends it.
			if (!viewport.CanRepeat(undo))
			{
				viewport.ClearRepeat();
				tell("Repeat Last repeats a Shift+D duplicate and move right after it: duplicate and move something first");
				return false;
			}
			const EditorViewport::RepeatRecord repeat = *viewport.GetRepeat();
			// The copies go under the originals' parents: where the originals cannot move, neither can they. Checked before
			// anything is copied, so a refusal leaves no step behind (not even one to redo).
			std::optional<TransformDrag> check = TransformDrag::Begin(context, GizmoOperation::Translate, repeat.Pivot);
			std::string error;
			if (!check || !check->CanApplyDelta(context, repeat.Delta, &error))
			{
				if (check)
					check->End(context);
				viewport.ClearRepeat();
				tell(fmt::format("The copies could not move: {}", error.empty() ? std::string("nothing is selected") : error));
				return false;
			}
			check->End(context);

			const uint64_t steps = undo.GetStepCount();
			if (!DuplicateSelection(context, commands) || undo.GetStepCount() != steps + 1)
			{
				// Nothing was copied, or the copy recorded no step of its own (a game started meanwhile): nothing to repeat onto.
				viewport.ClearRepeat();
				return false;
			}
			const uint64_t duplicateSerial = undo.GetLatestSerial();
			std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate, repeat.Pivot);
			if (!drag || !drag->Apply(context, repeat.Delta, &error))
			{
				// Checked above; a script that changed the scene meanwhile is all that is left: the copies go again.
				ST_WARN("Repeat Last: the copies could not move: {}", error.empty() ? std::string("nothing to move") : error);
				if (drag)
					drag->Cancel(context);
				context.Undo();
				viewport.ClearRepeat();
				return false;
			}
			drag->End(context);
			const std::optional<size_t> duplicate = undo.FindSerial(duplicateSerial);
			if (duplicate && undo.GetPosition() == *duplicate + 2
				&& undo.CombineLatest(duplicateSerial, fmt::format("{} and Move", undo.GetAction(*duplicate).GetName())))
			{
				RecordRepeat(context, repeat.Delta, repeat.Pivot);
			}
			else
			{
				viewport.ClearRepeat();
			}
			return true;
		}

		bool CopySelection(EditorContext& context, const EditorCommandRegistry& commands)
		{
			nlohmann::json entities = GetTopmostSelection(context);
			if (entities.empty())
				return false;
			const nlohmann::json copied = RunEditorCommand(context, commands, "entity.copy", { { "entities", std::move(entities) } });
			const nlohmann::json* data = copied.is_object() ? JsonUtils::Find(copied, "data") : nullptr;
			if (!data)
				return false;
			ImGui::SetClipboardText(JsonUtils::Dump(*data).c_str());
			return true;
		}

		void CutSelection(EditorContext& context, const EditorCommandRegistry& commands)
		{
			if (CopySelection(context, commands))
				DeleteSelection(context, commands);
		}

		bool CanPaste()
		{
			return ReadClipboard(c_EntityDataFormat).has_value();
		}

		void Paste(EditorContext& context, const EditorCommandRegistry& commands)
		{
			std::optional<nlohmann::json> data = ReadClipboard(c_EntityDataFormat);
			if (!data)
				return;
			nlohmann::json parameters = { { "data", std::move(*data) } };
			// Right after the primary selection, as its siblings.
			if (const Entity primary = context.GetPrimarySelection())
			{
				const Entity parent = primary.GetParent();
				parameters["parent"] = parent ? UUIDToJson(parent.GetUUID()) : nlohmann::json(nullptr);
				parameters["index"] = context.GetActiveScene()->GetSiblingIndex(primary) + 1;
			}
			SelectReturned(context, RunEditorCommand(context, commands, "entity.paste", parameters));
		}

		void SelectAll(EditorContext& context)
		{
			std::vector<UUID> all;
			for (const Entity entity : context.GetActiveScene()->GetEntitiesInHierarchyOrder())
				all.push_back(entity.GetUUID());
			context.SetSelection(std::move(all));
		}

		void DeselectAll(EditorContext& context)
		{
			context.ClearSelection();
		}

		void HideSelection(EditorContext& context, const EditorCommandRegistry& commands, bool unselected)
		{
			if (context.GetSelection().empty())
				return;
			RunEditorCommand(context, commands, "viewport.hide", { { "entities", ToJson(context.GetSelection()) }, { "unselected", unselected } });
		}

		void RevealHidden(EditorContext& context, const EditorCommandRegistry& commands)
		{
			const nlohmann::json result = RunEditorCommand(context, commands, "viewport.reveal");
			std::vector<UUID> revealed;
			if (result.is_object())
			{
				for (const nlohmann::json& id : result["revealed"])
				{
					if (const std::optional<UUID> uuid = UUIDFromJson(id))
						revealed.push_back(*uuid);
				}
			}
			if (!revealed.empty())
				context.SetSelection(std::move(revealed));
		}

		void ToggleLockSelection(EditorContext& context, const EditorCommandRegistry& commands)
		{
			const std::vector<UUID>& selection = context.GetSelection();
			if (selection.empty())
				return;
			context.GetViewport().SyncVisibility(context);
			const EditorVisibility& visibility = context.GetViewport().GetVisibility();
			const bool lock = std::any_of(selection.begin(), selection.end(), [&](UUID id) { return !visibility.IsLocked(id); });
			RunEditorCommand(context, commands, "viewport.lock", { { "entities", ToJson(selection) }, { "locked", lock } });
		}

		void SelectSimilar(EditorContext& context, const EditorCommandRegistry& commands, std::string_view by)
		{
			if (context.GetSelection().empty())
				return;
			const nlohmann::json result = RunEditorCommand(context, commands, "selection.similar", { { "by", std::string(by) } });
			// Nothing added would look like nothing happened: say so.
			if (result.is_object() && result.contains("found") && result["found"].empty())
			{
				EditorNotification notification;
				notification.Title = fmt::format("Nothing else has the same {}", by);
				notification.Message = "What is hidden for editing or locked is left out.";
				notification.Group = "SelectSimilar";
				context.GetNotifications().Post(std::move(notification));
			}
		}

		bool CanSelectSimilar(const EditorContext& context, std::string_view by)
		{
			const std::optional<SimilarKind> kind = SimilarKindFromString(by);
			const Ref<Scene>& scene = context.GetActiveScene();
			return kind && scene && ViewportSelection::CanFindSimilar(*scene, context.GetSelection(), *kind);
		}

		void SelectLinked(EditorContext& context, const EditorCommandRegistry& commands)
		{
			if (SelectionHasPrefab(context))
				SelectSimilar(context, commands, "prefab");
		}

		AssetHandle FindSelectedPrefab(const EditorContext& context)
		{
			const Entity root = PrefabInstances::FindInstanceRoot(context.GetPrimarySelection());
			if (!root)
				return UUID::Null();
			const AssetHandle prefab = PrefabInstances::GetPrefab(root);
			const EditorAssetManager* assets = context.GetAssetManager();
			return assets && assets->GetAssetType(prefab) == AssetType::Prefab ? prefab : UUID::Null();
		}

		bool SelectionHasPrefab(const EditorContext& context)
		{
			return ViewportSelection::HasPrefabInstance(*context.GetActiveScene(), context.GetSelection());
		}

		void ToggleLocalView(EditorContext& context, const EditorCommandRegistry& commands, uint32_t slot)
		{
			context.GetViewport().SyncVisibility(context);
			const bool leave = context.GetViewport().GetVisibility().IsLocalView(slot) || context.GetSelection().empty();
			nlohmann::json parameters = { { "view", slot } };
			if (leave)
				parameters["off"] = true;
			else
				parameters["entities"] = ToJson(context.GetSelection());
			RunEditorCommand(context, commands, "viewport.localView", parameters);
		}

		void SelectChildren(EditorContext& context)
		{
			Scene& scene = *context.GetActiveScene();
			std::vector<UUID> children;
			for (const UUID id : HierarchyView::GetTopmostInHierarchyOrder(scene, context.GetSelection()))
			{
				for (const Entity child : scene.GetEntityByUUID(id).GetChildren())
					children.push_back(child.GetUUID());
			}
			if (!children.empty())
				context.SetSelection(std::move(children));
		}

		void SelectHierarchy(EditorContext& context)
		{
			Scene& scene = *context.GetActiveScene();
			std::vector<UUID> all;
			// Depth first, each subtree in its children's order: the Hierarchy's order.
			std::vector<Entity> stack;
			for (const UUID id : HierarchyView::GetTopmostInHierarchyOrder(scene, context.GetSelection()))
			{
				stack.push_back(scene.GetEntityByUUID(id));
				while (!stack.empty())
				{
					const Entity entity = stack.back();
					stack.pop_back();
					all.push_back(entity.GetUUID());
					const std::vector<Entity> children = entity.GetChildren();
					stack.insert(stack.end(), children.rbegin(), children.rend());
				}
			}
			if (!all.empty())
				context.SetSelection(std::move(all));
		}

		void SelectParent(EditorContext& context)
		{
			Scene& scene = *context.GetActiveScene();
			std::vector<UUID> parents;
			std::unordered_set<UUID> seen;
			for (const UUID id : context.GetSelection())
			{
				const Entity entity = scene.GetEntityByUUID(id);
				if (!entity)
					continue;
				const Entity parent = entity.GetParent();
				const UUID chosen = parent ? parent.GetUUID() : id;
				if (seen.insert(chosen).second)
					parents.push_back(chosen);
			}
			if (!parents.empty())
				context.SetSelection(std::move(parents));
		}

		namespace
		{

			// Whether a selected entity has children, or a parent: what open menus enable their items by, every frame they
			// show. Worked out again only when the selection or the scene's hierarchy changed, never by walking the selection
			// every frame (Select All of a large scene). The selection's size and first entity are part of the key too: the
			// versions count per context and per scene, and another editor's scene can take a freed one's address (tests).
			struct SelectionFacts
			{
				const Scene* ForScene = nullptr;
				size_t SelectionSize = 0;
				UUID FirstSelected = UUID::Null();
				uint64_t SelectionVersion = 0;
				uint64_t HierarchyVersion = 0;
				bool HasChildren = false;
				bool HasParent = false;
			};

			const SelectionFacts& GetSelectionFacts(const EditorContext& context)
			{
				static SelectionFacts s_Facts;
				const Scene& scene = *context.GetActiveScene();
				const std::vector<UUID>& selection = context.GetSelection();
				const UUID first = selection.empty() ? UUID::Null() : selection.front();
				if (s_Facts.ForScene == &scene && s_Facts.SelectionSize == selection.size() && s_Facts.FirstSelected == first
					&& s_Facts.SelectionVersion == context.GetSelectionVersion() && s_Facts.HierarchyVersion == scene.GetHierarchyVersion())
					return s_Facts;
				s_Facts = { &scene, selection.size(), first, context.GetSelectionVersion(), scene.GetHierarchyVersion(), false, false };
				for (const UUID id : selection)
				{
					const Entity entity = scene.GetEntityByUUID(id);
					if (!entity)
						continue;
					s_Facts.HasChildren = s_Facts.HasChildren || scene.GetRegistry().get<HierarchyComponent>(entity).ChildCount > 0;
					s_Facts.HasParent = s_Facts.HasParent || static_cast<bool>(entity.GetParent());
					if (s_Facts.HasChildren && s_Facts.HasParent)
						break;
				}
				return s_Facts;
			}

		}

		bool SelectionHasChildren(const EditorContext& context)
		{
			return GetSelectionFacts(context).HasChildren;
		}

		bool SelectionHasParent(const EditorContext& context)
		{
			return GetSelectionFacts(context).HasParent;
		}

		void CreateEmptyChild(EditorContext& context, const EditorCommandRegistry& commands)
		{
			const Entity primary = context.GetPrimarySelection();
			if (!primary)
				return;
			const nlohmann::json created = RunEditorCommand(context, commands, "entity.create", { { "name", "Entity" }, { "parent", UUIDToJson(primary.GetUUID()) } });
			if (const std::optional<UUID> id = created.is_object() ? UUIDFromJson(created["id"]) : std::nullopt)
				context.Select(*id);
		}

		void ParentToActive(EditorContext& context, const EditorCommandRegistry& commands)
		{
			const Entity primary = context.GetPrimarySelection();
			if (!primary)
				return;
			Scene& scene = *context.GetActiveScene();
			std::vector<UUID> others;
			for (const UUID id : HierarchyView::GetTopmostInHierarchyOrder(scene, context.GetSelection()))
			{
				if (id != primary.GetUUID())
					others.push_back(id);
			}
			if (others.empty())
				return;
			RunEditorCommand(context, commands, "entity.setParent", { { "entities", ToJson(others) }, { "parent", UUIDToJson(primary.GetUUID()) } });
		}

		void ClearParent(EditorContext& context, const EditorCommandRegistry& commands)
		{
			if (!SelectionHasParent(context))
				return;
			RunEditorCommand(context, commands, "entity.setParent", { { "entities", GetTopmostSelection(context) }, { "parent", nullptr } });
		}

		void GroupSelection(EditorContext& context, const EditorCommandRegistry& commands, const std::function<void(UUID)>& rename)
		{
			if (context.GetSelection().empty())
				return;
			const nlohmann::json grouped = RunEditorCommand(context, commands, "entity.group", { { "entities", ToJson(context.GetSelection()) } });
			if (const std::optional<UUID> id = grouped.is_object() ? UUIDFromJson(grouped["id"]) : std::nullopt)
			{
				context.Select(*id);
				if (rename)
					rename(*id);
			}
		}

		void DrawSelectionMenuItems(EditorContext& context, const EditorCommandRegistry& commands, bool editable)
		{
			const auto item = [](const char* label, const char* action, const char* probe, bool enabled)
			{
				const bool chosen = ImGui::MenuItem(label, action ? KeymapInput::GetShortcutText(action) : nullptr, false, enabled);
				UI::ItemProbe::Record(probe, enabled);
				return chosen;
			};
			const bool selected = !context.GetSelection().empty();
			if (item("Deselect All", KeymapActions::c_DeselectAll, "Menu.Edit.DeselectAll", selected))
				DeselectAll(context);
			if (item("Select Children", nullptr, "Menu.Edit.SelectChildren", selected && SelectionHasChildren(context)))
				SelectChildren(context);
			if (item("Select Hierarchy", nullptr, "Menu.Edit.SelectHierarchy", selected))
				SelectHierarchy(context);
			if (item("Select Parent", nullptr, "Menu.Edit.SelectParent", selected && SelectionHasParent(context)))
				SelectParent(context);
			ImGui::Separator();
			if (item("Group", nullptr, "Menu.Edit.Group", selected && editable))
				GroupSelection(context, commands);
			if (item("Parent to Active", KeymapActions::c_ParentToActive, "Menu.Edit.ParentToActive", context.GetSelection().size() > 1 && editable))
				ParentToActive(context, commands);
			if (item("Clear Parent", KeymapActions::c_ClearParent, "Menu.Edit.ClearParent", selected && editable && SelectionHasParent(context)))
				ClearParent(context, commands);
		}

		void KeepHazeOut(EditorContext& context, const EditorCommandRegistry& commands, std::span<const UUID> probes)
		{
			nlohmann::json entities = nlohmann::json::array();
			for (const UUID probe : probes)
				entities.push_back(UUIDToJson(probe));
			const nlohmann::json result = RunEditorCommand(context, commands, "lighting.keepHazeOut", { { "entities", std::move(entities) } });
			if (result.is_null())
				return;
			std::vector<std::string> names;
			std::vector<UUID> baked;
			for (const nlohmann::json& id : result["entities"])
			{
				const Entity probe = context.GetEditScene()->GetEntityByUUID(UUIDFromJson(id).value_or(UUID::Null()));
				if (!probe || !probe.GetComponent<ReflectionProbeComponent>().Capture.IsValid())
					continue;
				names.push_back(probe.GetName());
				baked.push_back(probe.GetUUID());
			}
			EditorNotifications& notifications = context.GetNotifications();
			// The hint's own toast is answered.
			std::vector<uint64_t> answered;
			for (const EditorNotification& toast : notifications.GetActive())
			{
				if (toast.Group == c_RoomHazeGroup)
					answered.push_back(toast.Id);
			}
			for (const uint64_t id : answered)
				notifications.Dismiss(id);
			if (baked.empty())
				return;
			EditorNotification notification;
			notification.Level = NotificationLevel::Success;
			notification.Title = baked.size() == 1 ? fmt::format("Haze kept out of {}", names.front()) : fmt::format("Haze kept out of {} rooms", baked.size());
			notification.Message = baked.size() == 1 ? "Its probe still holds the haze: bake it again" : "Their probes still hold the haze: bake them again";
			notification.BakeProbes = std::move(baked);
			notification.Group = c_RoomHazeGroup;
			notifications.Post(std::move(notification));
		}

		void CopyPropertyValue(const PropertyInfo& property, const PropertyValue& value)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", c_PropertyValueFormat }, { "Version", 1 } } },
				{ "Type", PropertyTypeToString(property.Type) },
				{ "AssetType", AssetTypeToString(property.AssetFilter) },
				{ "Value", PropertyValueToJson(property, value) } };
			ImGui::SetClipboardText(JsonUtils::Dump(document).c_str());
		}

		std::optional<PropertyValue> ReadPropertyValue(const PropertyInfo& property)
		{
			const std::optional<nlohmann::json> document = ReadClipboard(c_PropertyValueFormat);
			if (!document)
				return std::nullopt;
			const nlohmann::json* type = JsonUtils::Find(*document, "Type");
			const nlohmann::json* assetType = JsonUtils::Find(*document, "AssetType");
			const nlohmann::json* value = JsonUtils::Find(*document, "Value");
			if (!type || !type->is_string() || type->get<std::string>() != PropertyTypeToString(property.Type) || !value)
				return std::nullopt;
			// An asset of one type is no value of a property that takes another (a texture is no material).
			if (property.Type == PropertyType::Asset && property.AssetFilter != AssetType::None
				&& (!assetType || !assetType->is_string() || assetType->get<std::string>() != AssetTypeToString(property.AssetFilter)))
				return std::nullopt;
			// The value as the property takes it (an enum's name among its values, a number within its range).
			return PropertyValueFromJson(property, *value);
		}

		void CopyComponentValues(const ComponentInfo& component, const nlohmann::json& values)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", c_ComponentValuesFormat }, { "Version", 1 } } },
				{ "Component", component.Name },
				{ "Values", GetSettableValues(component, values) } };
			ImGui::SetClipboardText(JsonUtils::Dump(document).c_str());
		}

		std::optional<nlohmann::json> ReadComponentValues(const ComponentInfo& component)
		{
			const std::optional<nlohmann::json> document = ReadClipboard(c_ComponentValuesFormat);
			if (!document)
				return std::nullopt;
			const nlohmann::json* name = JsonUtils::Find(*document, "Component");
			const nlohmann::json* values = JsonUtils::Find(*document, "Values");
			if (!name || !name->is_string() || !values || !values->is_object() || ComponentRegistry::Find(name->get<std::string>()) != &component)
				return std::nullopt;
			nlohmann::json settable = GetSettableValues(component, *values);
			if (settable.empty())
				return std::nullopt;
			return settable;
		}

		void DropSelectionToGround(EditorContext& context, const EditorCommandRegistry& commands)
		{
			if (context.GetSelection().empty())
				return;
			RunEditorCommand(context, commands, "entity.dropToGround", { { "entities", GetTopmostSelection(context) } });
		}

		std::optional<UUID> InstantiatePrefab(EditorContext& context, const EditorCommandRegistry& commands, UUID prefab, UUID parent)
		{
			nlohmann::json parameters = { { "prefab", UUIDToJson(prefab) } };
			if (parent.IsValid())
			{
				parameters["parent"] = UUIDToJson(parent);
			}
			else if (const Ref<Scene>& scene = context.GetActiveScene())
			{
				const EditorPlacement::Surface placed = EditorPlacement::FindPivotSurface(*scene, context.GetViewport().GetCamera());
				const glm::vec3 translation = EditorPlacement::RestOn(placed, EditorPlacement::GetPlacementBounds(context, prefab));
				parameters["components"] = { { "Transform", { { "Translation", { translation.x, translation.y, translation.z } } } } };
			}
			const nlohmann::json created = RunEditorCommand(context, commands, "prefab.instantiate", parameters);
			const std::optional<UUID> root = created.is_object() ? UUIDFromJson(created.value("id", nlohmann::json())) : std::nullopt;
			if (root)
				context.Select(*root);
			return root;
		}

		void PlaceAsset(EditorCommandRunner& runner, EditorContext& context, const EditorCommandRegistry& commands, const nlohmann::json& parameters)
		{
			// The context outlives the runner, whose destruction cancels what is pending first.
			runner.Run(context, commands, "asset.place", parameters, [&context](const EditorCommandResult& result)
			{
				if (!result.Success || !result.Value.is_object())
					return;
				if (const std::optional<UUID> root = UUIDFromJson(result.Value.value("id", nlohmann::json())))
					context.Select(*root);
			}, CommandOrigin { CommandSource::UI });
		}

		void HandleSelectionShortcuts(EditorContext& context, const EditorCommandRegistry& commands, bool selectAll)
		{
			if (ImGui::GetTopMostPopupModal() || !context.AcceptsEditShortcuts())
				return;
			// Only while this window or one inside it has the keyboard focus.
			using namespace KeymapActions;
			constexpr KeymapInput::Route c_Focused = KeymapInput::Route::Focused;
			if (KeymapInput::IsPressed(c_Delete, c_Focused))
				DeleteSelection(context, commands);
			if (KeymapInput::IsPressed(c_Duplicate, c_Focused))
				DuplicateSelection(context, commands);
			if (KeymapInput::IsPressed(c_Copy, c_Focused))
				CopySelection(context, commands);
			if (KeymapInput::IsPressed(c_Cut, c_Focused))
				CutSelection(context, commands);
			if (KeymapInput::IsPressed(c_Paste, c_Focused))
				Paste(context, commands);
			if (KeymapInput::IsPressed(c_DropToGround, c_Focused))
				DropSelectionToGround(context, commands);
			if (selectAll && KeymapInput::IsPressed(c_SelectAll, c_Focused))
				SelectAll(context);
			if (KeymapInput::IsPressed(c_DeselectAll, c_Focused))
				DeselectAll(context);
			if (KeymapInput::IsPressed(c_ParentToActive, c_Focused))
				ParentToActive(context, commands);
			if (KeymapInput::IsPressed(c_ClearParent, c_Focused))
				ClearParent(context, commands);
			if (KeymapInput::IsPressed(c_Hide, c_Focused))
				HideSelection(context, commands, false);
			if (KeymapInput::IsPressed(c_HideUnselected, c_Focused))
				HideSelection(context, commands, true);
			if (KeymapInput::IsPressed(c_Reveal, c_Focused))
				RevealHidden(context, commands);
			if (KeymapInput::IsPressed(c_SelectLinked, c_Focused))
				SelectLinked(context, commands);
		}

	}

}
