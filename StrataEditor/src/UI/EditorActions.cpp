#include "UI/EditorActions.h"

#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorNotifications.h"
#include "Editor/HierarchyView.h"
#include "Editor/PropertyEdit.h"
#include "UI/Icons.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Assert.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <optional>
#include <string>
#include <utility>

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

			// Selects the entities a command returned under "entities".
			void SelectReturned(EditorContext& context, const nlohmann::json& result)
			{
				if (!result.is_object())
					return;
				const nlohmann::json* entities = JsonUtils::Find(result, "entities");
				if (!entities || !entities->is_array())
					return;
				std::vector<UUID> selection;
				for (const nlohmann::json& id : *entities)
				{
					if (const std::optional<UUID> uuid = UUIDFromJson(id))
						selection.push_back(*uuid);
				}
				context.SetSelection(std::move(selection));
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

		void DuplicateSelection(EditorContext& context, const EditorCommandRegistry& commands)
		{
			nlohmann::json entities = GetTopmostSelection(context);
			if (entities.empty())
				return;
			SelectReturned(context, RunEditorCommand(context, commands, "entity.duplicate", { { "entities", std::move(entities) } }));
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
		}

	}

}
