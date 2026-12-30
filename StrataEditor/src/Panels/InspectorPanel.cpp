#include "Panels/InspectorPanel.h"

#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorNavDoors.h"
#include "Editor/EditorNavMesh.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorWorld.h"
#include "Editor/LocomotionStart.h"
#include "Editor/PlanarReflectionStatus.h"
#include "Editor/PrefabSync.h"
#include "Editor/ProbeBake.h"
#include "Editor/PropertyEdit.h"
#include "Editor/RoomHaze.h"
#include "Editor/SceneEdit.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ScriptEdit.h"
#include "Editor/ViewportToolSettings.h"
#include "UI/ComponentDrawers.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/EntityIcons.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Runtime/GameGraphicsService.h>
#include <Strata/Scene/ComponentAccess.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/PrefabOverrides.h>
#include <Strata/Scene/ProjectCollisionLayers.h>
#include <Strata/Scene/ProjectSceneTiming.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scripting/ScriptSystem.h>
#include <Strata/Scripting/ScriptingComponents.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr float c_AddComponentWidthInFontSizes = 14.0f;
		constexpr float c_AddComponentListHeightInFontSizes = 20.0f;

		const ImVec4& GetPlayStateColor(const EditorContext& context)
		{
			const UI::ThemeColors::PlayStateColors& colors = UI::GetThemeColors().PlayState;
			if (context.IsPaused())
				return colors.Paused;
			return context.GetSceneState() == SceneState::Simulate ? colors.Simulate : colors.Play;
		}

		nlohmann::json ToJson(std::span<const Entity> entities)
		{
			nlohmann::json ids = nlohmann::json::array();
			for (const Entity entity : entities)
				ids.push_back(UUIDToJson(entity.GetUUID()));
			return ids;
		}

		bool HasComponentOnAll(std::span<const Entity> entities, const ComponentInfo& info)
		{
			for (const Entity entity : entities)
			{
				if (!info.Has(entity.GetScene()->GetRegistry(), entity.GetHandle()))
					return false;
			}
			return true;
		}

		// The value a field shows: the live instance's while the scene plays, else the stored override or the default.
		PropertyValue GetShownFieldValue(Entity entity, const ScriptEntry& entry, const ScriptFieldInfo& field)
		{
			Scene* scene = entity.GetScene();
			if (const ScriptSystem* system = scene && scene->IsRunning() ? scene->GetSystem<ScriptSystem>() : nullptr)
			{
				if (std::optional<PropertyValue> live = system->GetFieldValue(entity, entry.ClassName, field.Name))
					return *live;
			}
			const ScriptFieldValue* stored = entry.FindField(field.Name);
			if (stored && stored->Value.index() == GetPropertyValueIndex(field.Type))
				return stored->Value;
			return field.DefaultValue;
		}

		// A script field of a prefab instance's entity that overrides its prefab ("Script", "<Class>.<Field>"): marked like
		// other overridden properties, Apply to Prefab and Revert on a right-click of its label.
		struct ScriptFieldOverrides
		{
			std::function<bool(const std::string& property)> IsOverridden;
			std::function<void(const std::string& property, const char* command)> Run; // prefab.apply or prefab.revert
			bool Model = false; // Imported models offer Revert only
		};

		void DrawScriptFields(EditorContext& context, Entity entity, const ScriptEntry& entry, const ScriptClassInfo& info,
			const ScriptFieldOverrides* overrides)
		{
			if (info.Fields.empty())
			{
				ImGui::TextDisabled("No fields");
				return;
			}
			// Laid out like the property tables (UI::BeginPropertyTable), with a column for the reset buttons.
			if (!ImGui::BeginTable("Fields", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV
				| ImGuiTableFlags_NoBordersInBodyUntilResize))
				return;
			ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.42f);
			ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.58f);
			ImGui::TableSetupColumn("Reset", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
			for (const ScriptFieldInfo& field : info.Fields)
			{
				ImGui::PushID(field.Name.c_str());
				const bool overridden = entry.FindField(field.Name) != nullptr;
				PropertyInfo property;
				property.Name = field.Name;
				property.DisplayName = Utils::PascalCaseToDisplayName(field.Name);
				property.Type = field.Type;
				PropertyValue value = GetShownFieldValue(entity, entry, field);

				const std::string tooltip = fmt::format("{} ({}), default {}{}", field.Name, PropertyTypeToString(field.Type),
					JsonUtils::Dump(ScriptEdit::FieldValueToJson(field.DefaultValue, field.Type)), overridden ? "; overridden on this entity" : "");
				const std::string prefabProperty = entry.ClassName + "." + field.Name;
				const std::string probe = fmt::format("Inspector.Script.{}", prefabProperty);
				UI::PropertyLabelOptions labelOptions;
				labelOptions.Overridden = overrides && overrides->IsOverridden(prefabProperty);
				UI::PropertyLabel(property.DisplayName, tooltip, probe, labelOptions);
				if (labelOptions.Overridden && ImGui::BeginPopupContextItem("FieldOverride"))
				{
					if (!overrides->Model && ImGui::MenuItem("Apply to Prefab"))
						overrides->Run(prefabProperty, "prefab.apply");
					UI::ItemProbe::Record(probe + ".Apply", !overrides->Model);
					if (ImGui::MenuItem("Revert"))
						overrides->Run(prefabProperty, "prefab.revert");
					UI::ItemProbe::Record(probe + ".Revert");
					ImGui::EndPopup();
				}
				const PropertyEditResult result = DrawPropertyWidget(property, value, *entity.GetScene());
				std::string error;
				if (result.Changed && !ScriptEdit::SetField(context, entity, entry.ClassName, field, value, &error))
					ST_WARN("{}.{}: {}", entry.ClassName, field.Name, error);
				if (result.Finished)
					context.GetUndoStack().BreakMerge();

				ImGui::TableSetColumnIndex(2);
				if (UI::IconButton("ResetField", Icons::RotateCcw, overridden ? "Reset to the class default" : "Uses the class default", overridden))
				{
					context.GetUndoStack().BreakMerge();
					if (!ScriptEdit::SetField(context, entity, entry.ClassName, field, std::nullopt, &error))
						ST_WARN("{}.{}: {}", entry.ClassName, field.Name, error);
					context.GetUndoStack().BreakMerge();
				}
				ImGui::PopID();
			}
			ImGui::EndTable();
		}

		// Without the class: what the entity stores for its fields, drawn as they are once the module is built (an entity and an
		// asset by their names) but not edited: what a field may be is the class's to say.
		void DrawStoredOverrides(Entity entity, const ScriptEntry& entry, bool moduleLoaded)
		{
			if (entry.Fields.empty())
			{
				ImGui::TextDisabled("No field overrides");
				return;
			}
			if (!UI::BeginPropertyTable("StoredFields"))
				return;
			for (const ScriptFieldValue& field : entry.Fields)
			{
				ImGui::PushID(field.Name.c_str());
				const std::string probe = fmt::format("Inspector.Script.{}.{}", entry.ClassName, field.Name);
				UI::PropertyLabel(Utils::PascalCaseToDisplayName(field.Name), fmt::format("{} ({}): {}", field.Name, PropertyTypeToString(field.Type),
					JsonUtils::Dump(ScriptEdit::FieldValueToJson(field.Value, field.Type))), probe);
				if (field.Value.index() == GetPropertyValueIndex(field.Type))
				{
					PropertyInfo property;
					property.Name = field.Name;
					property.Type = field.Type;
					PropertyValue value = field.Value;
					PropertyWidgetOptions options;
					options.ProbeKey = probe;
					options.DisabledHint = moduleLoaded ? "The script module has no such class: nothing can say what the field may be" : "Build the scripts to change this";
					ImGui::BeginDisabled();
					DrawPropertyWidget(property, value, *entity.GetScene(), options);
					ImGui::EndDisabled();
				}
				else
				{
					// A scene edited by hand: a value that is not of its field's type.
					const std::string text = fmt::format("Not a value of its type ({})", PropertyTypeToString(field.Type));
					ImGui::TextDisabled("%s", text.c_str());
					UI::ItemProbe::Record(probe, true, 0, text);
				}
				ImGui::PopID();
			}
			UI::EndPropertyTable();
		}

		// A file name made of a name an entity has: letters, digits, spaces, '-' and '_' only.
		std::string ToFileName(const std::string& name)
		{
			std::string result;
			for (const char character : name)
			{
				const unsigned char byte = static_cast<unsigned char>(character);
				result += std::isalnum(byte) || character == ' ' || character == '-' || character == '_' ? character : '_';
			}
			const size_t first = result.find_first_not_of(" _");
			return first == std::string::npos ? std::string("Material") : result.substr(first);
		}

		// An editable setting of the scene, as a property the property widgets draw, with its probe key
		// ("Inspector.Scene.<Name>").
		struct SceneSettingRow
		{
			PropertyInfo Property;
			std::string ProbeKey;
		};

		struct SceneSettingProperties
		{
			SceneSettingRow Gravity;
			SceneSettingRow FixedTimestep;
			SceneSettingRow MaxFixedSteps;
			// The physics world's room (SceneSettings::PhysicsCapacity): 0 sizes it automatically.
			SceneSettingRow MaxBodies;
			SceneSettingRow MaxContactConstraints;
			// Sub-scenes (SceneSettings::MaxEntitiesInstantiatedPerFrame, MaxEntitiesDestroyedPerFrame).
			SceneSettingRow MaxEntitiesInstantiated;
			SceneSettingRow MaxEntitiesDestroyed;
		};

		SceneSettingRow MakeSceneSettingRow(PropertyInfo property)
		{
			std::string probeKey = "Inspector.Scene." + property.Name;
			return SceneSettingRow { std::move(property), std::move(probeKey) };
		}

		const char* GetPhysicsHeader()
		{
			static const std::string s_Header = std::string(Icons::Orbit) + "  Physics";
			return s_Header.c_str();
		}

		const char* GetStreamingHeader()
		{
			// Not the Layers icon of the Collision Layers section above it.
			static const std::string s_Header = std::string(Icons::Download) + "  Streaming";
			return s_Header.c_str();
		}

		// The streaming section's summary ("5000 / 5000 entities per frame": created / destroyed).
		std::string DescribeStreaming(const SceneSettings& settings)
		{
			return fmt::format("{} / {} entities per frame", settings.MaxEntitiesInstantiatedPerFrame, settings.MaxEntitiesDestroyedPerFrame);
		}

		const char* GetSkyHeader()
		{
			static const std::string s_Header = std::string(Icons::CloudSun) + "  Sky";
			return s_Header.c_str();
		}

		// The physics section's summary: the gravity's strength and the fixed steps per second ("Gravity 9.81 m/s² · 60 steps/s"),
		// the project's when it sets the rate ("120 steps/s (project)").
		std::string DescribePhysics(const SceneSettings& settings, uint32_t projectRate)
		{
			const float gravity = glm::length(settings.Gravity);
			const std::string strength = gravity > 0.0f ? fmt::format("Gravity {:.3g} m/s\xC2\xB2", gravity) : std::string("No gravity");
			if (projectRate > 0)
				return fmt::format("{} \xC2\xB7 {} steps/s (project)", strength, projectRate);
			const float stepsPerSecond = settings.FixedTimestep > 0.0f ? 1.0f / settings.FixedTimestep : 0.0f;
			return fmt::format("{} \xC2\xB7 {:.4g} steps/s", strength, stepsPerSecond);
		}

		// Why the scene's step rows change nothing while the project sets the rate; empty when they apply.
		std::string DescribeStepInactiveReason(uint32_t projectRate)
		{
			if (projectRate == 0)
				return {};
			return fmt::format("The project's Fixed Rate (Project Settings > Physics > Timing: {} steps/s) overrides it; it applies when the Fixed Rate "
				"is Scene", projectRate);
		}

		// The fixed rate link's text: the project's rate, or the scene's own from its step.
		std::string DescribeFixedRate(const SceneSettings& settings, uint32_t projectRate)
		{
			if (projectRate > 0)
				return fmt::format("Fixed rate: the project's, {} steps/s", projectRate);
			const float stepsPerSecond = settings.FixedTimestep > 0.0f ? 1.0f / settings.FixedTimestep : 60.0f;
			return fmt::format("Fixed rate: the scene's, {:.4g} steps/s", stepsPerSecond);
		}

		// The sky section's summary: where the sky's light comes from.
		const char* DescribeSky(Entity sky)
		{
			if (!sky)
				return "None";
			const SkyLightComponent& light = sky.GetComponent<SkyLightComponent>();
			if (light.Source == SkyLightSource::Procedural)
				return "Procedural";
			if (light.Source == SkyLightSource::Atmosphere)
				return "Atmosphere";
			// Without a map, the sky light adds its ambient color.
			return light.EnvironmentMap.IsValid() ? "Environment map" : "Ambient color";
		}

		// What a capacity of 0 (sized automatically when play starts) reads as.
		constexpr std::string_view c_AutomaticCapacity = "Auto";

		PropertyInfo MakeCapacityProperty(const char* name, const char* displayName, const char* tooltip, uint32_t limit)
		{
			PropertyInfo property;
			property.Name = name;
			property.DisplayName = displayName;
			property.Tooltip = tooltip;
			property.Type = PropertyType::UInt;
			property.Min = 0.0f;
			property.Max = static_cast<float>(limit); // Powers of two: exact as floats
			property.Speed = 8.0f;
			return property;
		}

		const SceneSettingProperties& GetSceneSettingProperties()
		{
			static const SceneSettingProperties s_Properties = []()
			{
				PropertyInfo gravity;
				gravity.Name = "Gravity";
				gravity.DisplayName = "Gravity";
				gravity.Tooltip = "Acceleration of rigid bodies in m/s\xC2\xB2";
				gravity.Type = PropertyType::Vec3;
				gravity.Speed = 0.05f;
				PropertyInfo fixedTimestep;
				fixedTimestep.Name = "FixedTimestep";
				fixedTimestep.DisplayName = "Fixed Timestep";
				fixedTimestep.Tooltip = "Seconds per physics step (1/1000 to 1/10)";
				fixedTimestep.Type = PropertyType::Float;
				fixedTimestep.Min = 0.001f;
				fixedTimestep.Max = 0.1f;
				fixedTimestep.Speed = 0.0005f;
				PropertyInfo maxFixedSteps;
				maxFixedSteps.Name = "MaxFixedStepsPerFrame";
				maxFixedSteps.DisplayName = "Max Steps per Frame";
				maxFixedSteps.Tooltip = "Physics steps one frame may run at most (a slow frame drops the rest)";
				maxFixedSteps.Type = PropertyType::UInt;
				maxFixedSteps.Min = 1.0f;
				maxFixedSteps.Max = 64.0f;

				SceneSettingProperties properties;
				properties.Gravity = MakeSceneSettingRow(std::move(gravity));
				properties.FixedTimestep = MakeSceneSettingRow(std::move(fixedTimestep));
				properties.MaxFixedSteps = MakeSceneSettingRow(std::move(maxFixedSteps));
				properties.MaxBodies = MakeSceneSettingRow(MakeCapacityProperty("MaxBodies", "Max Bodies",
					"Bodies the physics world has room for when play starts (about 2 KiB each); Auto (0) sizes it from the bodies the scene "
					"starts with. The world grows while bodies are created beyond it: raise it for scenes that create many bodies while they play "
					"(up to 131,072 bodies are reserved at once)",
					PhysicsCapacitySettings::c_MaxBodiesLimit));
				properties.MaxContactConstraints = MakeSceneSettingRow(MakeCapacityProperty("MaxContactConstraints", "Max Contacts",
					"Contacts the physics world has room for when play starts (about 250 bytes each); Auto (0): sized from the bodies",
					PhysicsCapacitySettings::c_MaxContactConstraintsLimit));
				PropertyInfo maxEntitiesInstantiated;
				maxEntitiesInstantiated.Name = "MaxEntitiesInstantiatedPerFrame";
				maxEntitiesInstantiated.DisplayName = "Entities per Frame";
				maxEntitiesInstantiated.Tooltip = "Entities sub-scenes loading into the scene while it plays may create per frame, all together; a frame also "
					"stops creating after about 2 ms. Lower it if streamed parts of a level make frames long";
				maxEntitiesInstantiated.Type = PropertyType::UInt;
				maxEntitiesInstantiated.Min = 1.0f;
				maxEntitiesInstantiated.Max = static_cast<float>(SceneSettings::c_MaxEntitiesInstantiatedLimit); // A power of two: exact as a float
				maxEntitiesInstantiated.Speed = 50.0f;
				properties.MaxEntitiesInstantiated = MakeSceneSettingRow(std::move(maxEntitiesInstantiated));
				PropertyInfo maxEntitiesDestroyed;
				maxEntitiesDestroyed.Name = "MaxEntitiesDestroyedPerFrame";
				maxEntitiesDestroyed.DisplayName = "Destroyed per Frame";
				maxEntitiesDestroyed.Tooltip = "Entities sub-scenes being unloaded (a world's cells, streamed parts of a level) may destroy per frame, all "
					"together; they leave the game at once and go over the following frames. Creating and destroying together stop after about 2 ms "
					"a frame";
				maxEntitiesDestroyed.Type = PropertyType::UInt;
				maxEntitiesDestroyed.Min = 1.0f;
				maxEntitiesDestroyed.Max = static_cast<float>(SceneSettings::c_MaxEntitiesDestroyedLimit); // A power of two: exact as a float
				maxEntitiesDestroyed.Speed = 50.0f;
				properties.MaxEntitiesDestroyed = MakeSceneSettingRow(std::move(maxEntitiesDestroyed));
				return properties;
			}();
			return s_Properties;
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// Panel
	////////////////////////////////////////////////////////////////////////////////

	void InspectorPanel::OnImGuiRender(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		// A number typed into a field belongs to the selection it was typed for (and to the scene: playing swaps it).
		const UI::TypingTargetScope typing(context.GetSelectionVersion() * 0x9E3779B97F4A7C15ull ^ reinterpret_cast<uintptr_t>(context.GetActiveScene().get()));
		if (context.IsPlaying())
		{
			const bool paused = context.IsPaused();
			UI::Banner("Inspector.PlayBanner", paused ? Icons::Pause : Icons::Play,
				GetPlayBannerText(context), GetPlayStateColor(context));
			ImGui::Spacing();
		}
		// While a scene is being opened, the scene shown cannot change: its values show, disabled.
		const bool readOnly = DrawSceneLoadBanner("Inspector.SceneLoadBanner", context);
		ImGui::BeginDisabled(readOnly);
		DrawSelection(panelContext);
		ImGui::EndDisabled();
	}

	void InspectorPanel::DrawSelection(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		// The selection in selection order (the last is the primary one).
		std::vector<Entity> entities;
		entities.reserve(context.GetSelection().size());
		for (const UUID id : context.GetSelection())
		{
			if (Entity entity = context.GetActiveScene()->GetEntityByUUID(id))
				entities.push_back(entity);
		}
		if (entities.empty())
		{
			m_MaterialEditor.CommitPending(context);
			DrawSceneSettings(panelContext);
			if (!context.IsEditingPrefab())
				DrawSky(panelContext);
			return;
		}

		DrawHeader(context, commands, entities);
		// Prefab edit mode: the transform and the name of a top-level entity are each instance's own (never overrides), so
		// changing them here reaches no instance; its other components and everything below it do.
		if (context.IsEditingPrefab() && std::any_of(entities.begin(), entities.end(), [](Entity entity) { return !entity.GetParent(); }))
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(colors.TextSecondary, "%s The prefab's root: each instance places, turns, scales and names its own root, so "
				"changing its transform or name here changes no instance (only how new ones start). Its other components and its children reach "
				"the instances.", Icons::Info);
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record("Inspector.PrefabRootNote");
		}
		const std::optional<PrefabView> prefab = FindPrefabView(entities);
		if (prefab)
			DrawPrefabBar(panelContext, *prefab);
		for (const ComponentInfo* info : ComponentRegistry::GetAll())
		{
			// The name is the header's, the prefab link the prefab bar's; hidden and internal components are not shown.
			if (info->IsHidden() || HasFlag(info->Flags, ComponentFlags::NoSerialize) || info->TypeId == entt::type_id<NameComponent>().hash()
				|| info->TypeId == entt::type_id<PrefabInstanceComponent>().hash())
				continue;
			if (!HasComponentOnAll(entities, *info))
				continue;
			DrawComponent(panelContext, entities, *info, prefab ? &*prefab : nullptr);
		}
		if (entities.size() > 1)
		{
			ImGui::Spacing();
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
			ImGui::TextWrapped("Components that only some of the selected entities have are not shown.");
			ImGui::PopStyleColor();
		}

		ImGui::Spacing();
		const float buttonWidth = ImGui::GetFontSize() * c_AddComponentWidthInFontSizes;
		ImGui::SetCursorPosX(std::max((ImGui::GetContentRegionAvail().x - buttonWidth) * 0.5f, 0.0f) + ImGui::GetCursorPosX());
		if (UI::ActionButton("Inspector.AddComponent", Icons::Plus, "Add Component", "Add a component to the selected entities", {}, buttonWidth))
			ImGui::OpenPopup("AddComponent");
		DrawAddComponentPopup(context, commands, entities);
		if (std::optional<PendingCommand> pending = std::exchange(m_PendingPrefabCommand, std::nullopt))
			RunEditorCommand(context, commands, pending->Name, pending->Parameters);
	}

	void InspectorPanel::OnHidden(EditorPanelContext& context)
	{
		m_MaterialEditor.CommitPending(context.Context);
		m_SettingsDraft.reset();
		m_RotationEdit.reset();
		m_RunningDrag.Reset();
	}

	bool InspectorPanel::OpenFieldMenu(const PropertyInfo& property)
	{
		// Also over a disabled value: Copy works on read-only and inactive properties.
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		ImGui::PushID(property.Name.c_str());
		if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
			ImGui::OpenPopup(c_FieldMenu);
		ImGui::PopID();
		return hovered;
	}

	const std::vector<std::optional<PropertyValue>>& InspectorPanel::GetDefaults(const ComponentInfo& info)
	{
		auto it = m_Defaults.find(&info);
		if (it == m_Defaults.end())
			it = m_Defaults.emplace(&info, GetDefaultPropertyValues(info)).first;
		return it->second;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Header
	////////////////////////////////////////////////////////////////////////////////

	void InspectorPanel::DrawCellLine(EditorContext& context, const Scene& scene, Entity entity)
	{
		// In a world: the cell of the entity's top-level ancestor (O(depth), for the primary selection only).
		const EditorWorld* world = context.GetWorld();
		if (!world)
			return;
		const SubSceneID subScene = scene.GetSubSceneOf(entity);
		const SubSceneStatus* status = subScene != 0 ? scene.GetSubSceneStatus(subScene) : nullptr;
		const std::optional<WorldCellKey> key = status ? world->FindCellKey(status->Scene) : std::nullopt;
		const std::string text = key ? "Cell: " + world->DescribeKey(*key) : subScene != 0 ? std::string("Additive scene") : std::string("Persistent scene");
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		ImGui::TextColored(UI::GetThemeColors().TextSecondary, "%s", text.c_str());
		ImGui::PopFont();
		UI::ItemProbe::Record("Inspector.Cell", true, 0, text);
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
		{
			UI::Tooltip(key ? "The world cell the entity belongs to (through its top-level ancestor): it streams in and out with the cell"
				: subScene != 0 ? "The entity belongs to a scene loaded additively, not to a cell of the world"
				: "The entity is in the world's persistent scene, which never streams out");
		}
	}

	void InspectorPanel::DrawHeader(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const Entity primary = entities.back();
		Scene& scene = *primary.GetScene();
		const bool single = entities.size() == 1;

		// The icon, the name (or the count) and the active toggle on one line.
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Title);
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.Accent, "%s", single ? UI::GetEntityIcon(scene.GetRegistry(), primary.GetHandle()) : Icons::Layers);
		ImGui::PopFont();
		ImGui::SameLine();
		const float toggleWidth = ImGui::GetFrameHeight();
		const float nameWidth = std::max(ImGui::GetContentRegionAvail().x - toggleWidth - style.ItemSpacing.x, ImGui::GetFrameHeight());
		if (single)
		{
			// The text typed stays while the field is active; otherwise it shows the entity's name.
			const ImGuiID nameId = ImGui::GetID("##Name");
			if (ImGui::GetActiveID() != nameId || m_NameEntity != primary.GetUUID())
			{
				m_NameEntity = primary.GetUUID();
				m_NameText = primary.GetName();
			}
			ImGui::SetNextItemWidth(nameWidth);
			UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
			const bool entered = ImGui::InputTextWithHint("##Name", "Name", &m_NameText, ImGuiInputTextFlags_EnterReturnsTrue);
			ImGui::PopFont();
			UI::ItemProbe::Record("Inspector.Name");
			if ((entered || ImGui::IsItemDeactivatedAfterEdit()) && m_NameText != primary.GetName())
				RunEditorCommand(context, commands, "entity.rename", { { "entity", UUIDToJson(primary.GetUUID()) }, { "name", m_NameText } });
		}
		else
		{
			ImGui::AlignTextToFramePadding();
			UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
			ImGui::Text("%zu entities", entities.size());
			ImGui::PopFont();
			ImGui::SameLine(0.0f, 0.0f);
			ImGui::Dummy(ImVec2(std::max(nameWidth - ImGui::GetItemRectSize().x, 0.0f), ImGui::GetFrameHeight()));
		}

		ImGui::SameLine();
		bool active = primary.IsActive();
		bool mixed = false;
		for (const Entity entity : entities)
			mixed |= entity.IsActive() != active;
		ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
		if (ImGui::Checkbox("##Active", &active))
			RunEditorCommand(context, commands, "entity.setActive", { { "entities", ToJson(entities) }, { "active", mixed ? true : active } });
		ImGui::PopItemFlag();
		UI::ItemProbe::Record("Inspector.Active");
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
		{
			UI::Tooltip(mixed ? "Some of the entities are inactive: click to activate them all"
				: "Active: inactive entities and their children are neither simulated nor drawn");
		}

		// The ID (in the form commands take) with a copy button, and the world cell the entity belongs to.
		if (single)
		{
			const std::string id = UUIDToJson(primary.GetUUID()).get<std::string>();
			UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
			ImGui::AlignTextToFramePadding();
			ImGui::TextColored(colors.TextSecondary, "ID %s", id.c_str());
			ImGui::PopFont();
			ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
			if (UI::IconButton("Inspector.CopyID", Icons::Copy, "Copy the ID (as commands and scripts take it)"))
				ImGui::SetClipboardText(id.c_str());
			DrawCellLine(context, scene, primary);
		}
		ImGui::Spacing();
	}

	bool InspectorPanel::PrefabView::IsOverridden(std::string_view component, std::string_view property) const
	{
		return PrefabOverrides::IsOverridden(Overrides, PrefabEntity, component, property);
	}

	std::optional<InspectorPanel::PrefabView> InspectorPanel::FindPrefabView(std::span<const Entity> entities) const
	{
		if (entities.size() != 1)
			return std::nullopt;
		const Entity entity = entities.front();
		const PrefabInstanceComponent* link = entity.TryGetComponent<PrefabInstanceComponent>();
		const Entity root = PrefabInstances::FindInstanceRoot(entity);
		if (!link || !root)
			return std::nullopt;
		PrefabView view;
		view.Root = root.GetUUID();
		view.SceneEntity = entity.GetUUID();
		view.PrefabEntity = link->PrefabEntityID;
		view.Prefab = link->Prefab;
		view.Overrides = root.GetComponent<PrefabInstanceComponent>().Overrides;
		view.Model = AssetManager::HasActive() && AssetManager::GetActive()->GetAssetType(link->Prefab) == AssetType::Model;
		return view;
	}

	void InspectorPanel::SchedulePrefabCommand(std::string name, nlohmann::json parameters)
	{
		m_PendingPrefabCommand = PendingCommand { std::move(name), std::move(parameters) };
	}

	const std::vector<InspectorPanel::OverrideRow>& InspectorPanel::GetOverrideRows(EditorContext& context, const PrefabView& view)
	{
		const Scene* scene = context.GetActiveScene().get();
		const uint64_t undoVersion = context.GetUndoStack().GetVersion();
		OverrideRows& cache = m_OverrideRows;
		if (cache.ForScene == scene && cache.Root == view.Root && cache.UndoVersion == undoVersion && scene
			&& cache.HierarchyVersion == scene->GetHierarchyVersion() && cache.Overrides == view.Overrides)
			return cache.Rows;
		cache = OverrideRows { scene, view.Root, undoVersion, scene ? scene->GetHierarchyVersion() : 0, view.Overrides, {} };
		m_OverrideRowsBuilds++;
		// The instance's linked entities by their prefab entity ids, in one walk.
		std::unordered_map<UUID, Entity> linked;
		const Entity root = scene ? scene->GetEntityByUUID(view.Root) : Entity();
		std::vector<Entity> stack;
		if (root)
			stack.push_back(root);
		while (!stack.empty())
		{
			const Entity current = stack.back();
			stack.pop_back();
			const PrefabInstanceComponent* link = current.TryGetComponent<PrefabInstanceComponent>();
			if (link && link->Prefab == view.Prefab)
				linked.try_emplace(link->PrefabEntityID, current);
			const std::vector<Entity> children = current.GetChildren();
			stack.insert(stack.end(), children.rbegin(), children.rend());
		}
		for (const PrefabOverride& entry : view.Overrides)
		{
			const auto found = linked.find(entry.Entity);
			const Entity target = found != linked.end() ? found->second : Entity();
			const std::string what = entry.Kind == PrefabOverrideKind::RemovedEntity ? "Removed entity"
				: entry.Kind == PrefabOverrideKind::AddedComponent ? fmt::format("Added {}{}{}", entry.Component, entry.Property.empty() ? "" : " ", entry.Property)
				: entry.Kind == PrefabOverrideKind::RemovedComponent ? fmt::format("Removed {}{}{}", entry.Component, entry.Property.empty() ? "" : " ", entry.Property)
				: fmt::format("{}.{}", entry.Component, entry.Property);
			OverrideRow row;
			row.Target = target ? target.GetUUID() : UUID::Null();
			row.Label = fmt::format("{} \xC2\xB7 {}", target ? target.GetName() : std::string("(removed)"), what);
			row.Parameters = { { "entity", UUIDToJson(row.Target) }, { "component", entry.Component },
				{ "property", entry.Kind == PrefabOverrideKind::Property || PrefabOverrides::c_ScriptComponent == entry.Component ? entry.Property : std::string() } };
			cache.Rows.push_back(std::move(row));
		}
		return cache.Rows;
	}

	void InspectorPanel::DrawPrefabBar(EditorPanelContext& panelContext, const PrefabView& view)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		const ImGuiStyle& style = ImGui::GetStyle();
		std::string name = view.Model ? "Model" : "Prefab";
		if (AssetManager::HasActive())
		{
			if (const std::optional<AssetMetadata> metadata = AssetManager::GetActive()->GetMetadata(view.Prefab))
				name = metadata->Name.empty() ? metadata->Path : metadata->Name;
		}
		const nlohmann::json entity = UUIDToJson(view.SceneEntity);
		const nlohmann::json root = UUIDToJson(view.Root);

		ImGui::AlignTextToFramePadding();
		if (UI::LinkButton("Inspector.Prefab.Asset", name, view.Model ? Icons::Shapes : Icons::Package,
			view.Model ? "Show the model this instance comes from" : "Show the prefab this instance comes from") && panelContext.Shell)
			panelContext.Shell->ShowAsset(view.Prefab);
		ImGui::SameLine();
		if (UI::Chip("Inspector.Prefab.Select", Icons::MousePointer2, "Select", "Select the instance's root"))
			RunEditorCommand(context, commands, "prefab.select", { { "entity", entity } });
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		// A prefab opens in prefab edit mode; a model's content is its import's, so it shows in the Asset tab.
		if (!view.Model)
		{
			// Not while playing or while a scene or prefab is being opened: the mode replaces the edited scene.
			const bool editable = !context.IsPlaying() && !context.IsSceneLoading();
			ImGui::BeginDisabled(!editable);
			const bool edit = UI::Chip("Inspector.Prefab.Edit", Icons::Package, "Edit", editable ? "Edit the prefab alone (prefab edit mode): this scene "
				"waits behind it" : "Stop playing first (or wait until the scene or prefab being opened is open) to edit the prefab");
			ImGui::EndDisabled();
			if (edit && panelContext.Shell)
				panelContext.Shell->EditPrefab(view.Prefab);
		}
		else if (UI::Chip("Inspector.Prefab.Open", Icons::FolderOpen, "Open", "Show the model in the Asset tab and the Content Browser") && panelContext.Shell)
		{
			panelContext.Shell->ShowAsset(view.Prefab);
		}
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		const size_t count = view.Overrides.size();
		const std::string overrides = fmt::format("Overrides ({})", count);
		if (UI::Chip("Inspector.Prefab.Overrides", Icons::Layers, overrides.c_str(), "What this instance changed of its prefab: apply it to the prefab or revert it"))
			ImGui::OpenPopup("PrefabOverrides");

		if (ImGui::BeginPopup("PrefabOverrides"))
		{
			if (!view.Model && ImGui::MenuItem("Apply All to Prefab", nullptr, false, count > 0))
				SchedulePrefabCommand("prefab.apply", { { "entity", root }, { "force", true } });
			UI::ItemProbe::Record("Inspector.Prefab.ApplyAll", count > 0);
			// Also without an override: an entity that hangs below another part is none, and only this puts it back.
			const bool differs = count > 0 || (!context.IsPlaying() && context.GetActiveScene()
				&& context.GetPrefabSync().IsModified(context, context.GetActiveScene()->GetEntityByUUID(view.Root)));
			if (ImGui::MenuItem("Revert All", nullptr, false, differs))
				SchedulePrefabCommand("prefab.revert", { { "entity", root } });
			UI::ItemProbe::Record("Inspector.Prefab.RevertAll", differs);
			if (count > 0)
				ImGui::Separator();
			// Each override, under its entity and component: Apply and Revert (an entity the instance removed: Revert All).
			const std::vector<OverrideRow>& rows = GetOverrideRows(context, view);
			for (size_t index = 0; index < rows.size(); index++)
			{
				const OverrideRow& row = rows[index];
				const std::string label = fmt::format("{}###Override{}", row.Label, index);
				const bool open = ImGui::BeginMenu(label.c_str(), row.Target.IsValid());
				UI::ItemProbe::Record(fmt::format("Inspector.Prefab.Override.{}", index), row.Target.IsValid(), 0, row.Label);
				if (!open)
					continue;
				if (!view.Model && ImGui::MenuItem("Apply to Prefab"))
					SchedulePrefabCommand("prefab.apply", row.Parameters);
				if (ImGui::MenuItem("Revert"))
					SchedulePrefabCommand("prefab.revert", row.Parameters);
				ImGui::EndMenu();
			}
			ImGui::EndPopup();
		}
		ImGui::Spacing();
	}

	////////////////////////////////////////////////////////////////////////////////
	// Components
	////////////////////////////////////////////////////////////////////////////////

	void InspectorPanel::DrawComponent(EditorPanelContext& panelContext, std::span<const Entity> entities, const ComponentInfo& info, const PrefabView* prefab)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		const ImGuiStyle& style = ImGui::GetStyle();
		ImGui::PushID(info.Name.c_str());
		const float headerRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
		const std::string label = fmt::format("{}  {}", UI::GetComponentIcon(info), info.DisplayName);
		// The menu (Reset, Copy and Paste Values for components with settable properties, Remove for those people may remove:
		// not those the engine adds, such as prefab links), and Remove as a button. A component with neither, such as a prefab
		// link, has no menu.
		const bool removable = info.IsRemovable() && !HasFlag(info.Flags, ComponentFlags::EngineAdded);
		const bool settable = HasSettableProperties(info);
		// Overridden in its prefab instance: marked, with Apply and Revert in its menu.
		const bool overridden = prefab && prefab->IsOverridden(info.Name);
		const bool hasMenu = settable || removable || overridden;
		const bool open = UI::SectionHeader("Component", label.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
		if (overridden)
		{
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			const float bar = std::max(1.0f, std::floor(ImGui::GetFontSize() * 0.15f));
			ImGui::GetWindowDrawList()->AddRectFilled(min, ImVec2(min.x + bar, max.y), ImGui::GetColorU32(UI::GetThemeColors().Accent));
			UI::ItemProbe::RecordRect(fmt::format("Inspector.{}.Overridden", info.Name), min, max, true, ImGui::GetColorU32(UI::GetThemeColors().Accent));
		}
		if (hasMenu && ImGui::IsItemClicked(ImGuiMouseButton_Right))
			ImGui::OpenPopup("ComponentMenu");
		if (!info.Description.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
			UI::Tooltip(info.Description);

		const float buttons = ImGui::GetFrameHeight() * ((hasMenu ? 1.0f : 0.0f) + (removable ? 1.0f : 0.0f)) + (hasMenu && removable ? style.ItemInnerSpacing.x : 0.0f);
		if (hasMenu)
		{
			ImGui::SameLine(headerRight - buttons);
			const std::string menuId = fmt::format("Inspector.{}.Menu", info.Name);
			if (UI::IconButton(menuId.c_str(), Icons::EllipsisVertical, settable ? "Reset, copy, paste or remove" : "Remove"))
				ImGui::OpenPopup("ComponentMenu");
		}
		bool remove = false;
		if (removable)
		{
			ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
			const std::string removeId = fmt::format("Inspector.{}.Remove", info.Name);
			const std::string tooltip = "Remove " + info.DisplayName;
			remove = UI::IconButton(removeId.c_str(), Icons::X, tooltip.c_str());
		}
		DrawComponentMenu(context, commands, panelContext.Runner, entities, info, prefab);

		if (remove)
			RunEditorCommand(context, commands, "component.remove", { { "entities", ToJson(entities) }, { "component", info.Name } });
		// The menu may have removed it too.
		if (open && HasComponentOnAll(entities, info))
		{
			DrawMissingRequirements(context, commands, entities, info);
			if (info.TypeId == entt::type_id<ScriptComponent>().hash())
			{
				if (entities.size() == 1)
					DrawScripts(panelContext, entities.front(), prefab);
				else
					ImGui::TextDisabled("Select one entity to edit its scripts");
			}
			else if (info.Properties.empty())
			{
				ImGui::TextDisabled(info.SerializeExtra ? "Edited in its own section" : "No properties");
			}
			else
			{
				// Whether it shows and why not comes first: its values explain nothing to who sees no mirror.
				if (info.TypeId == entt::type_id<PlanarReflectionComponent>().hash() && entities.size() == 1)
					DrawPlanarReflectionStatus(panelContext, entities.front());
				// What the generic rows cannot show (a UIRect's anchor presets and margins), above them; they leave out what
				// the drawer showed in its own way.
				UI::ComponentDrawResult drawn;
				std::optional<UI::ComponentDrawOverrides> overrides;
				if (prefab)
				{
					overrides.emplace();
					overrides->IsOverridden = [prefab, &info](std::string_view property) { return prefab->IsOverridden(info.Name, property); };
					overrides->DrawMenu = [this, prefab, &info](std::span<const std::string_view> properties, std::string_view probeKey)
						{ DrawPropertyOverrideMenu(*prefab, info, properties, probeKey); };
				}
				UI::ComponentDrawers::Draw(context, commands, entities, info, overrides ? &*overrides : nullptr, drawn);
				DrawProperties(context, commands, entities, info, prefab, &drawn);
			}
			// The selection's sizes in the world under its Transform (UI/TransformDimensions), in a table of their own that shares
			// the property tables' label width.
			if (info.TypeId == entt::type_id<TransformComponent>().hash() && UI::BeginPropertyTable("Properties.Section"))
			{
				m_Dimensions.Draw(panelContext);
				UI::EndPropertyTable();
			}
			if (info.TypeId == entt::type_id<MeshRendererComponent>().hash())
				DrawMaterialSection(panelContext, entities);
			// A click on a mirror selects its plate: that tells why it does not show the room, as its reflection's own section does.
			if (info.TypeId == entt::type_id<MeshRendererComponent>().hash() && entities.size() == 1)
			{
				if (const Entity reflection = PlanarReflectionStatus::FindOfSurface(entities.front()))
					DrawMirrorStatus(panelContext, reflection);
			}
			if (info.TypeId == entt::type_id<AnimatorComponent>().hash() && entities.size() == 1)
				DrawAnimatorStart(panelContext, entities.front());
			if (info.TypeId == entt::type_id<AnimatorComponent>().hash())
				DrawAnimatorEditPose(context, commands);
			if (info.TypeId == entt::type_id<AnimatorComponent>().hash() && entities.size() == 1)
				DrawAnimatorState(context, entities.front());
			if (info.TypeId == entt::type_id<ReflectionProbeComponent>().hash())
				DrawReflectionProbeBake(panelContext, entities);
			if (info.TypeId == entt::type_id<NavMeshSurfaceComponent>().hash() && entities.size() == 1)
				DrawNavMeshSurfaceBake(panelContext, entities.front());
			if (info.TypeId == entt::type_id<NavAgentComponent>().hash() && entities.size() == 1)
				DrawNavAgentStatus(entities.front());
			if (info.TypeId == entt::type_id<NavDoorComponent>().hash() && entities.size() == 1)
				DrawNavDoorStatus(panelContext, entities.front());
			if (info.TypeId == entt::type_id<DirectionalLightComponent>().hash())
				DrawSunShadowQuality(panelContext, entities);
			if (info.TypeId == entt::type_id<PostProcessComponent>().hash())
				DrawReflectionsQuality(panelContext, entities);
			ImGui::Spacing();
		}
		ImGui::PopID();
	}

	void InspectorPanel::DrawMissingRequirements(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities,
		const ComponentInfo& info)
	{
		// Removing a component another one requires is allowed (ComponentInfo::Requires), which leaves that one without effect:
		// a UI Image without its UI Rect draws nothing. The section says so, with a button that adds it to those without it.
		for (const std::string& requiredName : info.Requires)
		{
			const ComponentInfo* required = ComponentRegistry::Find(requiredName);
			if (!required)
				continue;
			std::vector<Entity> missing;
			for (const Entity entity : entities)
			{
				if (!required->Has(entity.GetScene()->GetRegistry(), entity.GetHandle()))
					missing.push_back(entity);
			}
			if (missing.empty())
				continue;
			const std::string probe = fmt::format("Inspector.{}.Needs{}", info.Name, required->Name);
			const std::string text = entities.size() == 1
				? fmt::format("Needs a {}: without it this component has no effect.", required->DisplayName)
				: fmt::format("{} of the selected entities have no {}: without it this component has no effect there.", missing.size(), required->DisplayName);
			UI::Banner(probe.c_str(), Icons::TriangleAlert, text, UI::GetThemeColors().Warning);
			const std::string label = fmt::format("{}  Add {}", Icons::Plus, required->DisplayName);
			const bool add = ImGui::Button(label.c_str());
			UI::ItemProbe::Record(probe + ".Add", true, 0, label);
			if (add)
				RunEditorCommand(context, commands, "component.add", { { "entities", ToJson(missing) }, { "component", required->Name } });
		}
	}

	void InspectorPanel::DrawComponentMenu(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, std::span<const Entity> entities,
		const ComponentInfo& info, const PrefabView* prefab)
	{
		if (!ImGui::BeginPopup("ComponentMenu"))
			return;
		const nlohmann::json ids = ToJson(entities);
		const std::string probe = fmt::format("Inspector.{}.Menu.", info.Name);
		if (prefab && prefab->IsOverridden(info.Name))
		{
			const nlohmann::json parameters = { { "entity", UUIDToJson(prefab->SceneEntity) }, { "component", info.Name } };
			if (!prefab->Model && ImGui::MenuItem("Apply to Prefab"))
				SchedulePrefabCommand("prefab.apply", parameters);
			UI::ItemProbe::Record(probe + "Apply", !prefab->Model);
			if (ImGui::MenuItem("Revert to Prefab"))
				SchedulePrefabCommand("prefab.revert", parameters);
			UI::ItemProbe::Record(probe + "Revert");
			ImGui::Separator();
		}
		// Reset, Copy and Paste work on the properties component.set can set; a component without any has none of them.
		const bool settable = HasSettableProperties(info);
		if (settable)
		{
			if (ImGui::MenuItem("Reset"))
				RunEditorCommand(context, commands, "component.set", { { "entities", ids }, { "component", info.Name }, { "values", GetDefaultComponentValues(info) } });
			UI::ItemProbe::Record(probe + "Reset");
			if (ImGui::MenuItem("Copy Values"))
			{
				// The primary entity's.
				const nlohmann::json values = RunEditorCommand(context, commands, "component.get",
					{ { "entity", UUIDToJson(entities.back().GetUUID()) }, { "component", info.Name } });
				if (values.is_object() && values.contains("values"))
					EditorActions::CopyComponentValues(info, values["values"]);
			}
			UI::ItemProbe::Record(probe + "Copy");
			const std::optional<nlohmann::json> clipboard = EditorActions::ReadComponentValues(info);
			const std::string pasteLabel = entities.size() == 1 ? std::string("Paste Values") : fmt::format("Paste Values to {} Entities", entities.size());
			if (ImGui::MenuItem(pasteLabel.c_str(), nullptr, false, clipboard.has_value()))
				RunEditorCommand(context, commands, "component.set", { { "entities", ids }, { "component", info.Name }, { "values", *clipboard } });
			UI::ItemProbe::Record(probe + "Paste", clipboard.has_value());
		}
		// A mesh that shows an emissive panel made a real light (lighting.makeAreaLight), one entity at a time.
		if (info.Name == "MeshRenderer")
		{
			const bool makesLight = entities.size() == 1 && !context.IsPlaying();
			if (settable)
				ImGui::Separator();
			if (ImGui::MenuItem("Make Area Light", nullptr, false, makesLight))
				RunEditorCommandDeferred(runner, context, commands, "lighting.makeAreaLight", { { "entity", UUIDToJson(entities.back().GetUUID()) } });
			UI::ItemProbe::Record(probe + "MakeAreaLight", makesLight);
		}
		if (info.IsRemovable() && !HasFlag(info.Flags, ComponentFlags::EngineAdded))
		{
			if (settable || info.Name == "MeshRenderer")
				ImGui::Separator();
			if (ImGui::MenuItem("Remove"))
				RunEditorCommand(context, commands, "component.remove", { { "entities", ids }, { "component", info.Name } });
			UI::ItemProbe::Record(probe + "Remove");
		}
		ImGui::EndPopup();
	}

	void InspectorPanel::DrawPropertyOverrideMenu(const PrefabView& prefab, const ComponentInfo& info, std::span<const std::string_view> properties,
		std::string_view probeKey)
	{
		ImGui::PushID(probeKey.data(), probeKey.data() + probeKey.size());
		if (ImGui::BeginPopupContextItem("PropertyOverride"))
		{
			DrawPropertyOverrideItems(prefab, info, properties, probeKey);
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}

	void InspectorPanel::DrawPropertyOverrideItems(const PrefabView& prefab, const ComponentInfo& info, std::span<const std::string_view> properties,
		std::string_view probeKey)
	{
		{
			const bool several = properties.size() > 1;
			for (const std::string_view property : properties)
			{
				const nlohmann::json parameters = { { "entity", UUIDToJson(prefab.SceneEntity) }, { "component", info.Name }, { "property", property } };
				// With several properties each item names its own.
				const PropertyInfo* found = info.FindProperty(property);
				const std::string_view name = found ? std::string_view(found->DisplayName) : property;
				const std::string apply = several ? fmt::format("Apply {} to Prefab", name) : std::string("Apply to Prefab");
				const std::string revert = several ? fmt::format("Revert {}", name) : std::string("Revert");
				const std::string suffix = several ? fmt::format(".{}", property) : std::string();
				if (!prefab.Model && ImGui::MenuItem(apply.c_str()))
					SchedulePrefabCommand("prefab.apply", parameters);
				UI::ItemProbe::Record(fmt::format("{}.Apply{}", probeKey, suffix), !prefab.Model);
				if (ImGui::MenuItem(revert.c_str()))
					SchedulePrefabCommand("prefab.revert", parameters);
				UI::ItemProbe::Record(fmt::format("{}.Revert{}", probeKey, suffix));
			}
		}
	}

	void InspectorPanel::SetFieldValue(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
		const PropertyValue& value)
	{
		// The whole value for every entity: given as the value shown too, no component is left out where the first entity
		// has it already (SetPropertyWithUndo writes equal values whole).
		std::string error;
		const bool done = entities.size() == 1 ? SetPropertyWithUndo(context, entities.front(), info, property, value, &error)
			: SetPropertyWithUndo(context, entities, info, property, value, value, &error);
		if (!done)
			ST_WARN("{}.{}: {}", info.Name, property.Name, error);
		context.GetUndoStack().BreakMerge();
		m_RotationEdit.reset();
	}

	void InspectorPanel::HandleFieldShortcuts(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
		const PropertyValue& shown, bool mixed, const PropertyValue* defaultValue, bool editable)
	{
		// Never while a field types or drags: its own keys (Ctrl+C in a text field) stay its own.
		if (ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive() || ImGui::GetTopMostPopupModal())
			return;
		using namespace KeymapActions;
		constexpr KeymapInput::Route c_Hovered = KeymapInput::Route::Hovered;
		if (KeymapInput::IsPressed(c_FieldCopy, c_Hovered) && !mixed)
			EditorActions::CopyPropertyValue(property, shown);
		if (KeymapInput::IsPressed(c_FieldPaste, c_Hovered) && editable)
		{
			if (const std::optional<PropertyValue> pasted = EditorActions::ReadPropertyValue(property))
				SetFieldValue(context, entities, info, property, *pasted);
		}
		if (KeymapInput::IsPressed(c_FieldReset, c_Hovered) && editable && defaultValue && (mixed || !(shown == *defaultValue)))
			SetFieldValue(context, entities, info, property, *defaultValue);
	}

	void InspectorPanel::DrawFieldMenu(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
		const PropertyValue& shown, bool mixed, const PropertyValue* defaultValue, bool editable, const PrefabView* overriddenIn, const std::string& probeKey)
	{
		ImGui::PushID(property.Name.c_str());
		if (!ImGui::BeginPopup(c_FieldMenu))
		{
			ImGui::PopID();
			return;
		}
		using namespace KeymapActions;
		if (ImGui::MenuItem("Copy", KeymapInput::GetShortcutText(c_FieldCopy), false, !mixed))
			EditorActions::CopyPropertyValue(property, shown);
		UI::ItemProbe::Record(probeKey + ".Copy", !mixed);
		const std::optional<PropertyValue> pasted = editable ? EditorActions::ReadPropertyValue(property) : std::nullopt;
		if (ImGui::MenuItem("Paste", KeymapInput::GetShortcutText(c_FieldPaste), false, pasted.has_value()))
			SetFieldValue(context, entities, info, property, *pasted);
		UI::ItemProbe::Record(probeKey + ".Paste", pasted.has_value());
		const bool resettable = editable && defaultValue && (mixed || !(shown == *defaultValue));
		if (ImGui::MenuItem("Reset to Default", KeymapInput::GetShortcutText(c_FieldReset), false, resettable))
			SetFieldValue(context, entities, info, property, *defaultValue);
		UI::ItemProbe::Record(probeKey + ".Reset", resettable);
		if (overriddenIn)
		{
			ImGui::Separator();
			const std::string_view name = property.Name;
			DrawPropertyOverrideItems(*overriddenIn, info, std::span(&name, 1), probeKey);
		}
		ImGui::EndPopup();
		ImGui::PopID();
	}

	const std::vector<InspectorPanel::PropertyGroup>& InspectorPanel::GetPropertyGroups(const ComponentInfo& info)
	{
		if (const auto it = m_PropertyGroups.find(&info); it != m_PropertyGroups.end())
			return it->second;
		std::vector<PropertyGroup> groups;
		groups.push_back({});
		for (size_t index = 0; index < info.Properties.size(); index++)
		{
			const std::string& section = info.Properties[index].Section;
			auto group = std::find_if(groups.begin(), groups.end(), [&section](const PropertyGroup& candidate) { return candidate.Section == section; });
			if (group == groups.end())
			{
				groups.push_back({ section, fmt::format("Inspector.{}.Section.{}", info.Name, section), {} });
				group = std::prev(groups.end());
			}
			group->Properties.push_back(index);
		}
		return m_PropertyGroups.emplace(&info, std::move(groups)).first->second;
	}

	void InspectorPanel::DrawProperties(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
		const PrefabView* prefab, const UI::ComponentDrawResult* drawn)
	{
		const auto isDrawn = [&info, drawn](size_t index)
		{
			const PropertyInfo& property = info.Properties[index];
			return !property.IsHidden() && !property.IsTransient() && !(drawn && drawn->Replaces(property.Name));
		};
		bool tableOpen = false;
		int tables = 0;
		for (const PropertyGroup& group : GetPropertyGroups(info))
		{
			if (std::none_of(group.Properties.begin(), group.Properties.end(), isDrawn))
				continue;
			if (!group.Section.empty())
			{
				if (tableOpen)
					UI::EndPropertyTable();
				tableOpen = false;
				UI::PropertyGroupHeading(group.Section, group.ProbeKey);
			}
			if (!tableOpen)
			{
				// Instances of the window's one property table (BeginPropertyTable): they share the label width.
				tableOpen = UI::BeginPropertyTable(tables == 0 ? "Properties" : "Properties.Section");
				tables++;
				if (!tableOpen)
					continue;
			}
			for (const size_t index : group.Properties)
			{
				if (isDrawn(index))
					DrawPropertyRow(context, commands, entities, info, prefab, index);
			}
		}
		if (tableOpen)
			UI::EndPropertyTable();
	}

	void InspectorPanel::DrawPropertyRow(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
		const PrefabView* prefab, size_t index)
	{
		const std::vector<std::optional<PropertyValue>>& defaults = GetDefaults(info);
		Scene& scene = *entities.front().GetScene();
		const PropertyInfo& property = info.Properties[index];
		const std::optional<SharedPropertyValue> shared = GetSharedProperty(entities, info, property);
		if (!shared)
			return;

		const std::string probe = fmt::format("Inspector.{}.{}", info.Name, property.Name);
		const std::string inactive = GetSharedInactiveReason(entities, info, property);
		UI::PropertyLabelOptions labelOptions;
		labelOptions.Overridden = prefab && prefab->IsOverridden(info.Name, property.Name);
		labelOptions.InactiveReason = inactive;
		UI::PropertyLabel(property.DisplayName, property.Tooltip, probe, labelOptions);
		bool hovered = OpenFieldMenu(property);
		const PropertyValue* defaultValue = index < defaults.size() && defaults[index] ? &*defaults[index] : nullptr;
		const bool editable = !property.IsReadOnly() && inactive.empty() && !property.IsTransient();
		DrawFieldMenu(context, entities, info, property, shared->Value, shared->Mixed, defaultValue, editable, labelOptions.Overridden ? prefab : nullptr, probe);
		// A row whose edit means more than setting the property draws its own value.
		if (const UI::PropertyDrawer* drawer = UI::PropertyDrawers::Find(info.TypeId, property.Name))
		{
			const UI::PropertyDrawContext row { commands, entities, info, property, shared->Value, shared->Mixed, property.IsReadOnly() || !inactive.empty(), probe };
			ImGui::BeginGroup();
			const bool drawn = (*drawer)(context, row);
			ImGui::EndGroup();
			if (drawn)
			{
				hovered = OpenFieldMenu(property) || hovered;
				if (hovered)
					HandleFieldShortcuts(context, entities, info, property, shared->Value, shared->Mixed, defaultValue, editable);
				return;
			}
		}
		PropertyWidgetOptions options;
		options.Mixed = shared->Mixed;
		options.MixedComponents = shared->MixedComponents;
		options.DefaultValue = defaultValue;
		options.ProbeKey = probe;
		// Rotations show the angles last typed or dragged for the entity while they still give its rotation (RotationHints).
		std::optional<glm::vec3> rotationHint;
		if (std::holds_alternative<glm::quat>(shared->Value))
			rotationHint = context.GetRotationHints().Find(entities.front().GetUUID(), info.Name, property.Name, std::get<glm::quat>(shared->Value));
		options.EulerHint = rotationHint ? &*rotationHint : nullptr;
		PropertyValue value = shared->Value;
		// An inactive property shows its value disabled: changing it would change nothing (its label says why).
		ImGui::BeginDisabled(property.IsReadOnly() || !inactive.empty());
		ImGui::BeginGroup();
		const PropertyEditResult result = DrawPropertyWidget(property, value, scene, options);
		ImGui::EndGroup();
		ImGui::EndDisabled();
		hovered = OpenFieldMenu(property) || hovered;
		if (hovered && !result.Changed)
			HandleFieldShortcuts(context, entities, info, property, shared->Value, shared->Mixed, defaultValue, editable);
		const PropertyInfo* const edited = &property;
		if (!m_RunningDrag.Follow(context, entities, info, property.Name, { &edited, 1 }, result.Changed, result.Cancelled) && result.Changed)
		{
			// Several entities: the components (axes) the edit changed are written, each entity keeps its own others.
			std::string error;
			const bool partial = std::any_of(result.ChangedComponents.begin(), result.ChangedComponents.end(), [](bool changed) { return changed; });
			bool set = false;
			if (entities.size() == 1)
			{
				set = SetPropertyWithUndo(context, entities.front(), info, property, value, &error);
				if (set && property.Type == PropertyType::Quat)
					context.GetRotationHints().Record(entities.front().GetUUID(), info.Name, property.Name, result.EulerAngles);
			}
			else if (partial && property.Type == PropertyType::Quat)
				set = UpdateRotationEdit(context, entities, info, property, result, &error);
			else if (partial)
				set = SetPropertyComponentsWithUndo(context, entities, info, property, value, result.ChangedComponents, &error);
			else
				set = SetPropertyWithUndo(context, entities, info, property, shared->Value, value, &error);
			if (!set)
				ST_WARN("{}.{}: {}", info.Name, property.Name, error);
		}
		// A cancelled drag's rotation shows the angles it showed before: the drag kept its own for the entity meanwhile.
		if (result.Cancelled && property.Type == PropertyType::Quat && entities.size() == 1)
			context.GetRotationHints().Record(entities.front().GetUUID(), info.Name, property.Name, result.EulerAngles);
		if (result.Finished)
		{
			context.GetUndoStack().BreakMerge();
			// The next edit reads the entities' angles again, as the fields show them then.
			m_RotationEdit.reset();
			m_RunningDrag.Reset();
		}
	}

	bool InspectorPanel::UpdateRotationEdit(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
		const PropertyEditResult& result, std::string* outError)
	{
		if (!m_RotationEdit || !m_RotationEdit->Continues(entities, info, property))
			m_RotationEdit = RotationAnglesEdit::Begin(entities, info, property, result.EulerAnglesBefore, outError);
		return m_RotationEdit && m_RotationEdit->Update(context, entities, info, property, result.EulerAngles, result.ChangedComponents, outError);
	}

	void InspectorPanel::DrawMaterialSection(EditorPanelContext& panelContext, std::span<const Entity> entities)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ComponentInfo* info = ComponentRegistry::Find<MeshRendererComponent>();
		const PropertyInfo* property = info ? info->FindProperty("Material") : nullptr;
		const std::optional<SharedPropertyValue> shared = property ? GetSharedProperty(entities, *info, *property) : std::nullopt;
		if (!shared)
			return;
		const AssetHandle material = std::get<UUID>(shared->Value);

		// A new material of the project for the selected entities: the file (material.create), then the component (one undo
		// step of the scene).
		const bool canCreate = context.HasProject() && !context.IsPlaying();
		UI::ButtonStyle style;
		style.Enabled = canCreate;
		ImGui::Indent(ImGui::GetStyle().IndentSpacing * 0.5f);
		if (UI::ToolbarButton("Inspector.MeshRenderer.NewMaterial", Icons::Plus, "New Material",
			canCreate ? "Create a material of the project (Materials/) and give it to the selected entities. For cubes and planes it starts with "
						"UV Projection Box (Object), so a texture keeps its size on a block of any size; other meshes start with Mesh"
					  : (context.IsPlaying() ? "Stop playing to create materials" : "Open a project to create materials"), style))
		{
			const std::filesystem::path assets = context.GetProject()->GetAssetDirectory();
			const std::string name = ToFileName(entities.back().GetName());
			const std::filesystem::path file = FileSystem::GetUniquePath(assets / "Materials" / FileSystem::FromUTF8(name + ".stmat"));
			std::string relative = FileSystem::ToUTF8(FileSystem::GetRelativePath(file, assets));
			std::replace(relative.begin(), relative.end(), '\\', '/');
			// Blocks (the built-in cube and plane, which the Create menu makes) lay their textures in meters in their own axes, so a
			// texture keeps its size on a block of any size; other meshes read their own texture coordinates.
			const bool blocks = std::all_of(entities.begin(), entities.end(), [](Entity entity)
			{
				if (!entity.HasComponent<MeshRendererComponent>())
					return false;
				const AssetHandle mesh = entity.GetComponent<MeshRendererComponent>().Mesh;
				return mesh == BuiltinAssets::CubeMesh || mesh == BuiltinAssets::PlaneMesh;
			});
			nlohmann::json parameters = { { "path", relative } };
			if (blocks)
				parameters["properties"] = { { "UVProjection", "BoxObject" } };
			const nlohmann::json created = RunEditorCommand(context, commands, "material.create", parameters);
			if (created.is_object() && created.contains("asset"))
			{
				RunEditorCommand(context, commands, "component.set", { { "entities", ToJson(entities) }, { "component", info->Name },
					{ "values", { { "Material", created["asset"] } } } });
			}
		}

		if (shared->Mixed)
		{
			ImGui::TextColored(colors.TextSecondary, "The selected entities use different materials");
		}
		else if (material.IsValid())
		{
			std::string name = material.ToString();
			if (AssetManager::HasActive())
			{
				if (const std::optional<AssetMetadata> metadata = AssetManager::GetActive()->GetMetadata(material))
					name = metadata->Name.empty() ? metadata->Path : metadata->Name;
			}
			const bool open = ImGui::TreeNodeEx("EditMaterial", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding, "%s  Edit material (shared)",
				Icons::Palette);
			UI::ItemProbe::Record("Inspector.MeshRenderer.EditMaterial");
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip(fmt::format("{}: changes apply to every entity that uses this material", name));
			if (open)
			{
				m_MaterialEditor.Draw(panelContext, material, "Inspector.Material");
				ImGui::TreePop();
			}
		}
		ImGui::Unindent(ImGui::GetStyle().IndentSpacing * 0.5f);
	}

	void InspectorPanel::DrawAnimatorStart(EditorPanelContext& panelContext, Entity entity)
	{
		EditorContext& context = panelContext.Context;
		const EditorAssetManager* assets = context.GetAssetManager();
		const AnimatorComponent& animator = entity.GetComponent<AnimatorComponent>();
		if (!assets || !panelContext.Shell || context.IsPlaying() || animator.Controller.IsValid() || !animator.Skeleton.IsValid())
			return;
		// Looked up again when the skeleton or the project's assets change.
		if (m_AnimatorStart.Skeleton != animator.Skeleton || m_AnimatorStart.ChangeVersion != assets->GetChangeVersion())
			m_AnimatorStart = { animator.Skeleton, assets->GetChangeVersion(), LocomotionStart::FindModelWithClips(*assets, animator.Skeleton) };
		if (!m_AnimatorStart.Model.IsValid())
			return;
		ImGui::Spacing();
		if (UI::ToolbarButton("Inspector.Animator.MakeItWalk", Icons::Footprints, "Make It Walk...",
			"It plays one clip now. This makes an animation graph from its model's clips: it stands, walks and runs as it moves (animgraph.startLocomotion)"))
		{
			panelContext.Shell->ShowStartLocomotion(m_AnimatorStart.Model, UUID::Null());
		}
	}

	void InspectorPanel::DrawAnimatorEditPose(EditorContext& context, const EditorCommandRegistry& commands)
	{
		// The editor's setting (ViewportToolSettings::EditPose, also in the Scene view's Camera menu), offered where animation is
		// set up: a Blender user looks for it here, not under a chip named Camera. It is one setting for every character, which
		// the note under it says without a hover (Blender's Pose Position belongs to one armature).
		const Ref<Scene>& scene = context.GetActiveScene();
		if ((scene && scene->IsRunning()) || !UI::BeginPropertyTable("Inspector.Animator.EditPose"))
			return;
		const AnimationEditPose pose = context.GetViewport().GetToolSettings().EditPose;
		UI::PropertyLabel("Edit Pose", "What animated characters show while the scene does not play, in every view of it: the first frame of "
			"what they play on start (their controller's default state, else the Animator's clip), or their skeleton's rest pose. An editor "
			"setting for every character, not saved with the entity (viewport.setSettings editPose)", "Inspector.Animator.EditPose.Label");
		ImGui::SetNextItemWidth(-FLT_MIN);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const float width = ImGui::CalcItemWidth();
		const bool open = ImGui::BeginCombo("##EditPose", GetEditPoseLabel(pose));
		// The combo's own rectangle: while it is open, its list's items come after it.
		UI::ItemProbe::RecordRect("Inspector.Animator.EditPose", min, ImVec2(min.x + width, min.y + ImGui::GetFrameHeight()), true, 0,
			AnimationEditPoseToString(pose));
		if (open)
		{
			for (const AnimationEditPose choice : c_EditPoses)
			{
				UI::PushSelectionColors(choice == pose);
				// Through the command, as the person's (the activity journal shows the switch): a view setting, no undo step.
				if (ImGui::Selectable(GetEditPoseLabel(choice), choice == pose) && choice != pose)
					RunEditorCommand(context, commands, "viewport.setSettings", { { "editPose", AnimationEditPoseToString(choice) } });
				UI::PopSelectionColors();
				UI::ItemProbe::Record(fmt::format("Inspector.Animator.EditPose.{}", choice == AnimationEditPose::ClipStart ? "ClipStart" : "Rest"));
			}
			ImGui::EndCombo();
		}
		UI::EndPropertyTable();
		ImGui::TextColored(UI::GetThemeColors().TextSecondary, "%s", "Edit Pose is an editor setting: it applies to every character.");
		UI::ItemProbe::Record("Inspector.Animator.EditPose.Note");
	}

	void InspectorPanel::DrawAnimatorState(EditorContext& context, Entity entity)
	{
		const Ref<Scene>& scene = context.GetActiveScene();
		AnimationSystem* system = scene && scene->IsRunning() ? scene->GetSystem<AnimationSystem>() : nullptr;
		if (!system)
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::Spacing();
		if (!system->FindInstance(entity))
		{
			ImGui::TextColored(colors.TextSecondary, "%s  Not animating: the entity is inactive", Icons::Bone);
			return;
		}
		const std::optional<std::string> state = system->GetCurrentState(entity);
		const std::optional<std::string> blendSource = system->GetBlendSource(entity);
		const std::vector<AnimatorParameterValue> parameters = system->GetParameters(entity);
		if (!UI::BeginPropertyTable("Inspector.Animator.Live"))
			return;
		UI::PropertyLabel("State", "The state the animator is in (a clip played directly has none); while a cross-fade runs, the state it comes "
			"from and the state it goes to", "Inspector.Animator.State");
		const auto describe = [](const std::string& name) { return name.empty() ? std::string("(clip)") : name; };
		std::string stateText = state && !state->empty() ? *state : std::string(system->FindInstance(entity)->IsPlaying() ? "(clip)" : "(not playing)");
		if (blendSource)
			stateText = fmt::format("{}  {}  {}", describe(*blendSource), Icons::ArrowRight, stateText);
		ImGui::TextUnformatted(stateText.c_str());
		UI::ItemProbe::Record("Inspector.Animator.State", true, 0, stateText);
		UI::PropertyLabel("Time", "The state's time over its clip's duration, counting loops", "Inspector.Animator.Time");
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Body);
		ImGui::Text("%.2f", system->GetNormalizedTime(entity));
		ImGui::PopFont();
		UI::EndPropertyTable();
		if (parameters.empty())
			return;
		// The controller's parameters under a heading of their own: the component's properties above have names such as Speed too.
		ImGui::Spacing();
		ImGui::TextColored(colors.TextSecondary, "Parameters");
		UI::ItemProbe::Record("Inspector.Animator.Parameters");
		if (!UI::BeginPropertyTable("Inspector.Animator.LiveParameters"))
			return;
		for (const AnimatorParameterValue& parameter : parameters)
		{
			UI::PropertyLabel(parameter.Name, fmt::format("{} parameter of the controller", AnimationParameterTypeToString(parameter.Type)));
			UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Body);
			if (parameter.Type == AnimationParameterType::Float)
				ImGui::Text("%.3f", parameter.Value);
			else
				ImGui::TextColored(parameter.Value != 0.0f ? colors.Text : colors.TextSecondary, "%s", parameter.Value != 0.0f ? "true" : "false");
			ImGui::PopFont();
		}
		UI::EndPropertyTable();
	}

	void InspectorPanel::DrawAddComponentPopup(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities)
	{
		// Constraints only for the popup's window: set while no other window could take them.
		if (ImGui::IsPopupOpen("AddComponent"))
		{
			ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetFontSize() * c_AddComponentWidthInFontSizes, 0.0f),
				ImVec2(FLT_MAX, ImGui::GetFontSize() * c_AddComponentListHeightInFontSizes));
		}
		if (!ImGui::BeginPopup("AddComponent"))
			return;
		if (ImGui::IsWindowAppearing())
		{
			m_ComponentFilter.clear();
			ImGui::SetKeyboardFocusHere();
		}
		UI::SearchField("Inspector.AddComponent.Search", m_ComponentFilter);
		const std::string filter = StringUtils::ToLower(m_ComponentFilter);

		// Grouped by category, in registration order within each: those that some selected entity lacks. A word that is in no name finds
		// what a description says ("mirror").
		std::map<std::string, std::vector<const ComponentInfo*>> categories;
		std::map<std::string, std::vector<const ComponentInfo*>> described;
		for (const ComponentInfo* info : ComponentRegistry::GetAll())
		{
			if (!info->IsAddable() || HasComponentOnAll(entities, *info))
				continue;
			const std::string category = info->Category.empty() ? "General" : info->Category;
			if (filter.empty() || StringUtils::ToLower(info->DisplayName).find(filter) != std::string::npos)
				categories[category].push_back(info);
			else if (StringUtils::ToLower(info->Description).find(filter) != std::string::npos)
				described[category].push_back(info);
		}
		if (categories.empty())
			categories = std::move(described);

		for (const auto& [category, infos] : categories)
		{
			ImGui::SeparatorText(category.c_str());
			for (const ComponentInfo* info : infos)
			{
				const std::string label = fmt::format("{}  {}", UI::GetComponentIcon(*info), info->DisplayName);
				const bool chosen = ImGui::Selectable(label.c_str());
				UI::ItemProbe::Record("Inspector.AddComponent." + info->Name);
				if (chosen)
				{
					RunEditorCommand(context, commands, "component.add", { { "entities", ToJson(entities) }, { "component", info->Name } });
					ImGui::CloseCurrentPopup();
				}
				if (!info->Description.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
					UI::Tooltip(info->Description);
			}
		}
		if (categories.empty())
			ImGui::TextDisabled("No components match");
		ImGui::EndPopup();
	}

	void InspectorPanel::DrawScripts(EditorPanelContext& panelContext, Entity entity, const PrefabView* prefab)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		std::optional<ScriptFieldOverrides> fieldOverrides;
		if (prefab)
		{
			fieldOverrides = ScriptFieldOverrides {
				[prefab](const std::string& property) { return prefab->IsOverridden(PrefabOverrides::c_ScriptComponent, property); },
				[this, entity = prefab->SceneEntity](const std::string& property, const char* command)
				{
					SchedulePrefabCommand(command, { { "entity", UUIDToJson(entity) }, { "component", PrefabOverrides::c_ScriptComponent },
						{ "property", property } });
				},
				prefab->Model };
		}
		const Ref<ScriptEngine>& engine = context.GetScriptEngine();
		const bool moduleLoaded = engine && engine->IsModuleLoaded();
		if (!moduleLoaded)
		{
			const bool building = context.GetScriptBuilder().IsRunning();
			const char* text = building ? "The scripts are being built: their fields can be edited once that is done."
				: "The scripts are not built yet: build them to edit their fields. Play builds them too.";
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
			ImGui::TextWrapped("%s", text);
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("Inspector.Script.NotBuilt", true, 0, text);
			if (!building && UI::ToolbarButton("Inspector.Script.Build", Icons::Hammer, "Build Scripts", "Build the project's scripts and load them", UI::ButtonStyle { .Enabled = context.HasProject() }))
				RunEditorCommandDeferred(panelContext.Runner, context, commands, "script.build");
		}

		// A copy: removing a script changes the component while it is drawn.
		const std::vector<ScriptEntry> entries = entity.GetComponent<ScriptComponent>().Scripts;
		const std::string entityID = UUIDToJson(entity.GetUUID()).get<std::string>();
		for (const ScriptEntry& entry : entries)
		{
			ImGui::PushID(entry.ClassName.c_str());
			const float headerRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
			const bool open = ImGui::TreeNodeEx("##Script", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_SpanAvailWidth
				| ImGuiTreeNodeFlags_FramePadding, "%s  %s", Icons::FileCode, entry.ClassName.c_str());
			ImGui::SameLine(headerRight - ImGui::GetFrameHeight());
			const std::string removeTooltip = "Remove the script " + entry.ClassName;
			const bool remove = UI::IconButton("RemoveScript", Icons::X, removeTooltip.c_str());

			if (open)
			{
				const ScriptClassInfo* info = moduleLoaded ? engine->FindClass(entry.ClassName) : nullptr;
				if (info)
				{
					DrawScriptFields(context, entity, entry, *info, fieldOverrides ? &*fieldOverrides : nullptr);
				}
				else
				{
					if (moduleLoaded)
						ImGui::TextColored(UI::GetThemeColors().Warning, "The script module has no class '%s'", entry.ClassName.c_str());
					DrawStoredOverrides(entity, entry, moduleLoaded);
				}
				ImGui::TreePop();
			}
			ImGui::PopID();

			if (remove)
			{
				RunEditorCommand(context, commands, "script.remove", { { "entity", entityID }, { "class", entry.ClassName } });
				return;
			}
		}

		if (!moduleLoaded)
			return;
		ImGui::SetNextItemWidth(-FLT_MIN);
		if (ImGui::BeginCombo("##AddScript", "Add Script..."))
		{
			bool any = false;
			for (const ScriptClassInfo& info : engine->GetClasses())
			{
				const bool attached = std::any_of(entries.begin(), entries.end(), [&](const ScriptEntry& entry) { return entry.ClassName == info.Name; });
				if (attached)
					continue;
				any = true;
				if (ImGui::Selectable(info.Name.c_str()))
					RunEditorCommand(context, commands, "script.add", { { "entity", entityID }, { "class", info.Name } });
			}
			if (!any)
				ImGui::TextDisabled("Every script class is attached");
			ImGui::EndCombo();
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Scene settings (nothing selected)
	////////////////////////////////////////////////////////////////////////////////

	void InspectorPanel::DrawSceneSettings(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		Scene& scene = *context.GetActiveScene();
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Title);
		ImGui::AlignTextToFramePadding();
		// Prefab edit mode: a prefab has no scene settings (its instances run with their scene's), so none are offered.
		const bool prefab = context.IsEditingPrefab();
		ImGui::TextColored(colors.Accent, "%s", prefab ? Icons::Package : Icons::Clapperboard);
		ImGui::PopFont();
		ImGui::SameLine();
		ImGui::BeginGroup();
		UI::Heading(scene.GetName(), UI::TextSize::Body);
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		ImGui::TextColored(colors.TextSecondary, "%s \xC2\xB7 %zu %s \xC2\xB7 select an entity to edit it", prefab ? "Prefab" : "Scene",
			scene.GetEntityCount(), scene.GetEntityCount() == 1 ? "entity" : "entities");
		ImGui::PopFont();
		ImGui::EndGroup();
		UI::ItemProbe::Record("Inspector.SceneSettings");
		ImGui::Spacing();
		if (prefab)
		{
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(colors.TextSecondary, "A prefab has no scene settings: its instances run with the settings of their scene. Back in the "
				"Hierarchy returns to '%s'.", context.GetParkedScene()->GetName().c_str());
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record("Inspector.SceneSettings.Prefab");
			return;
		}

		// The sections start closed, their headers summing up what they hold: their rows are live widgets, which cost frame
		// time while they are drawn, and they are opened to be edited (each keeps its state while the editor runs).
		SceneSettings shown = m_SettingsDraft.value_or(scene.GetSettings());
		const uint32_t projectRate = scene.GetProjectFixedRate();
		if (!m_PhysicsSummary || m_PhysicsSummary->Gravity != shown.Gravity || m_PhysicsSummary->FixedTimestep != shown.FixedTimestep
			|| m_PhysicsSummary->ProjectRate != projectRate)
		{
			m_PhysicsSummary = PhysicsSummary { shown.Gravity, shown.FixedTimestep, projectRate, DescribePhysics(shown, projectRate),
				DescribeStepInactiveReason(projectRate), DescribeFixedRate(shown, projectRate) };
		}
		if (!m_StreamingSummary || m_StreamingSummary->MaxEntitiesInstantiatedPerFrame != shown.MaxEntitiesInstantiatedPerFrame
			|| m_StreamingSummary->MaxEntitiesDestroyedPerFrame != shown.MaxEntitiesDestroyedPerFrame)
		{
			m_StreamingSummary = StreamingSummary { shown.MaxEntitiesInstantiatedPerFrame, shown.MaxEntitiesDestroyedPerFrame, DescribeStreaming(shown) };
		}
		const SceneSettingProperties& properties = GetSceneSettingProperties();
		const SceneSettings defaults;
		bool changed = false;
		bool finished = false;
		bool cancelled = false;
		// A row with an inactive reason shows its value disabled, as component properties with one do: changing it would change
		// nothing now (its label says why).
		auto draw = [&](const SceneSettingRow& row, PropertyValue value, const PropertyValue& fallback, std::string_view zeroLabel, std::string_view inactiveReason,
			auto&& apply)
		{
			UI::PropertyLabelOptions labelOptions;
			labelOptions.InactiveReason = inactiveReason;
			UI::PropertyLabel(row.Property.DisplayName, row.Property.Tooltip, row.ProbeKey, labelOptions);
			PropertyWidgetOptions options;
			options.DefaultValue = &fallback;
			options.ProbeKey = row.ProbeKey;
			options.ZeroLabel = zeroLabel;
			ImGui::BeginDisabled(!inactiveReason.empty());
			const PropertyEditResult result = DrawPropertyWidget(row.Property, value, scene, options);
			ImGui::EndDisabled();
			if (result.Changed)
				apply(value);
			changed |= result.Changed;
			finished |= result.Finished;
			cancelled |= result.Cancelled;
		};
		if (UI::SectionHeader("Inspector.Physics", GetPhysicsHeader(), ImGuiTreeNodeFlags_None, m_PhysicsSummary->Text))
		{
			if (UI::BeginPropertyTable("Settings"))
			{
				draw(properties.Gravity, shown.Gravity, PropertyValue(defaults.Gravity), {}, {},
					[&](const PropertyValue& value) { shown.Gravity = std::get<glm::vec3>(value); });
				// The project's fixed rate, when it sets one, overrides the scene's step and its cap.
				const std::string_view stepInactive = m_PhysicsSummary->InactiveReason;
				draw(properties.FixedTimestep, shown.FixedTimestep, PropertyValue(defaults.FixedTimestep), {}, stepInactive,
					[&](const PropertyValue& value) { shown.FixedTimestep = std::get<float>(value); });
				draw(properties.MaxFixedSteps, shown.MaxFixedStepsPerFrame, PropertyValue(defaults.MaxFixedStepsPerFrame), {}, stepInactive,
					[&](const PropertyValue& value) { shown.MaxFixedStepsPerFrame = std::get<uint32_t>(value); });
				// Capacities take effect when a physics world is created (the next play start); 0, the default, sizes them from the
				// scene (shown as "Auto"). A typed value is not clamped by the field, and scene.setSettings refuses one over the
				// limit: it becomes the limit.
				PhysicsCapacitySettings& capacity = shown.PhysicsCapacity;
				draw(properties.MaxBodies, capacity.MaxBodies, PropertyValue(defaults.PhysicsCapacity.MaxBodies), c_AutomaticCapacity, {}, [&](const PropertyValue& value)
					{ capacity.MaxBodies = std::min(std::get<uint32_t>(value), PhysicsCapacitySettings::c_MaxBodiesLimit); });
				draw(properties.MaxContactConstraints, capacity.MaxContactConstraints, PropertyValue(defaults.PhysicsCapacity.MaxContactConstraints), c_AutomaticCapacity,
					{}, [&](const PropertyValue& value)
					{ capacity.MaxContactConstraints = std::min(std::get<uint32_t>(value), PhysicsCapacitySettings::c_MaxContactConstraintsLimit); });
				UI::EndPropertyTable();
			}
		}
		// The collision layers the scene runs with are the project's, edited in Project Settings, and so are its fixed rate (when
		// the project sets one) and its quality.
		DrawCollisionLayersLink(panelContext);
		DrawFixedRateLink(panelContext);
		DrawGraphicsQualityLink(panelContext);
		if (UI::SectionHeader("Inspector.Streaming", GetStreamingHeader(), ImGuiTreeNodeFlags_None, m_StreamingSummary->Text))
		{
			if (UI::BeginPropertyTable("StreamingSettings"))
			{
				// A typed value is not clamped by the field, and scene.setSettings refuses one out of range: it is clamped here.
				draw(properties.MaxEntitiesInstantiated, shown.MaxEntitiesInstantiatedPerFrame, PropertyValue(defaults.MaxEntitiesInstantiatedPerFrame), {}, {},
					[&](const PropertyValue& value)
					{ shown.MaxEntitiesInstantiatedPerFrame = std::clamp(std::get<uint32_t>(value), 1u, SceneSettings::c_MaxEntitiesInstantiatedLimit); });
				draw(properties.MaxEntitiesDestroyed, shown.MaxEntitiesDestroyedPerFrame, PropertyValue(defaults.MaxEntitiesDestroyedPerFrame), {}, {},
					[&](const PropertyValue& value)
					{ shown.MaxEntitiesDestroyedPerFrame = std::clamp(std::get<uint32_t>(value), 1u, SceneSettings::c_MaxEntitiesDestroyedLimit); });
				UI::EndPropertyTable();
			}
		}
		// A drag shows its value here and applies it once, when it ends: one scene.setSettings, one undo step.
		if (changed)
			m_SettingsDraft = shown;
		if (cancelled)
			m_SettingsDraft.reset();
		if (finished && m_SettingsDraft)
		{
			const SceneSettings settings = *m_SettingsDraft;
			m_SettingsDraft.reset();
			const PhysicsCapacitySettings& capacity = settings.PhysicsCapacity;
			RunEditorCommand(context, commands, "scene.setSettings", {
				{ "gravity", { settings.Gravity.x, settings.Gravity.y, settings.Gravity.z } },
				{ "fixedTimestep", settings.FixedTimestep },
				{ "maxFixedStepsPerFrame", settings.MaxFixedStepsPerFrame },
				{ "maxEntitiesInstantiatedPerFrame", settings.MaxEntitiesInstantiatedPerFrame },
				{ "maxEntitiesDestroyedPerFrame", settings.MaxEntitiesDestroyedPerFrame },
				{ "physicsCapacity", { { "maxBodies", capacity.MaxBodies }, { "maxContactConstraints", capacity.MaxContactConstraints } } } });
		}
	}

	void InspectorPanel::DrawCollisionLayersLink(EditorPanelContext& panelContext)
	{
		const PhysicsLayerSettings& layers = panelContext.Context.GetActiveScene()->GetPhysicsLayers();
		const size_t named = static_cast<size_t>(std::count_if(layers.Names.begin(), layers.Names.end(), [](const std::string& name) { return !name.empty(); }));
		const std::string text = fmt::format("Collision layers: {} named", named);
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(text.c_str());
		UI::ItemProbe::Record("Inspector.Layers", true, 0, text);
		ImGui::SameLine();
		if (UI::LinkButton("Inspector.Layers.Open", "Project Settings", Icons::ExternalLink, "Name the project's collision layers and choose which collide")
			&& panelContext.Shell)
		{
			panelContext.Shell->ShowProjectSettings(ProjectCollisionLayers::c_SectionId);
		}
	}

	void InspectorPanel::DrawFixedRateLink(EditorPanelContext& panelContext)
	{
		// DrawSceneSettings formatted the text this frame, from the rate the scene runs at.
		const std::string& text = m_PhysicsSummary->RateText;
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(text.c_str());
		UI::ItemProbe::Record("Inspector.FixedRate", true, 0, text);
		ImGui::SameLine();
		if (UI::LinkButton("Inspector.FixedRate.Open", "Project Settings", Icons::ExternalLink, "Choose the project's fixed rate") && panelContext.Shell)
			panelContext.Shell->ShowProjectSettings(ProjectSceneTiming::c_SectionId);
	}

	void InspectorPanel::DrawSunShadowQuality(EditorPanelContext& panelContext, std::span<const Entity> entities)
	{
		// What the Scene view's latest frame drew (its renderer's stats) and with which quality: the editor camera's at the
		// view's setting, the scene's camera at the game's (GetSceneViewQuality). Else the project's quality resolved for 1080
		// rows.
		EditorContext& context = panelContext.Context;
		const RendererQualitySettings& project = RendererQuality::GetProjectQuality();
		const ViewportRenderer* renderer = context.GetViewport().FindRenderer();
		const SceneRendererStats* stats = renderer ? &renderer->GetStats() : nullptr;
		const bool casts = std::any_of(entities.begin(), entities.end(), [](Entity entity)
			{ return entity.HasComponent<DirectionalLightComponent>() && entity.GetComponent<DirectionalLightComponent>().CastShadows; });
		SunShadowLine line;
		line.ProjectPreset = static_cast<int32_t>(project.Preset);
		if (!casts)
		{
			line.What = SunShadowLine::Kind::NoShadows;
		}
		else if (stats && stats->ShadowMapSize > 0)
		{
			line.Cascades = stats->Quality.ShadowCascades;
			line.Size = stats->ShadowMapSize;
			line.DrawnPreset = static_cast<int32_t>(stats->Quality.Preset);
			line.What = SunShadowLine::Kind::Project;
			if (renderer->GetRenderStamp().FromScene)
			{
				// The game's quality: the project's unless the player (or a command line) chose the preset.
				const std::optional<GameGraphicsSource> source = context.GetGameGraphics().GetSource("Preset");
				if (source && *source != GameGraphicsSource::Project)
				{
					line.What = SunShadowLine::Kind::Game;
					line.GameSource = static_cast<int32_t>(*source);
				}
			}
			else if (context.GetViewport().GetSettings().Quality != ViewportQuality::Project)
			{
				line.What = SunShadowLine::Kind::View;
			}
		}
		else
		{
			line.Rows = 1080;
			line.Cascades = project.ShadowCascades;
			line.Size = RendererQuality::ResolveShadowMapSize(project.ShadowResolution, line.Rows);
		}
		if (!line.Matches(m_SunShadowLine) || m_SunShadowLine.Text.empty())
		{
			const char* projectName = RendererQuality::PresetToString(project.Preset);
			const char* drawnName = line.DrawnPreset >= 0 ? RendererQuality::PresetToString(static_cast<RendererQualityPreset>(line.DrawnPreset)) : "";
			switch (line.What)
			{
				case SunShadowLine::Kind::NoShadows:
					line.Text = "No shadow maps: Cast Shadows is off";
					break;
				case SunShadowLine::Kind::Estimate:
					line.Text = fmt::format("Shadow maps: {} x {} at {} rows (Graphics Quality: {})", line.Cascades, line.Size, line.Rows, projectName);
					break;
				case SunShadowLine::Kind::Project:
					line.Text = fmt::format("Shadow maps: {} x {} (Graphics Quality: {})", line.Cascades, line.Size, projectName);
					break;
				case SunShadowLine::Kind::View:
					line.Text = fmt::format("Shadow maps: {} x {} in the Scene view ({}; the project: {})", line.Cascades, line.Size, drawnName, projectName);
					break;
				case SunShadowLine::Kind::Game:
					line.Text = fmt::format("Shadow maps: {} x {} through the scene's camera ({}, {}; the project: {})", line.Cascades, line.Size, drawnName,
						DescribeGraphicsSource(static_cast<GameGraphicsSource>(line.GameSource)), projectName);
					break;
			}
			m_SunShadowLine = std::move(line);
		}
		// Wrapped, with the link under it: the line is long for a narrow Inspector.
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(m_SunShadowLine.Text.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("Inspector.DirectionalLight.ShadowQuality", true, 0, m_SunShadowLine.Text);
		if (UI::LinkButton("Inspector.DirectionalLight.ShadowQuality.Open", "Graphics Quality", Icons::ExternalLink, "Shadow-map resolution and "
			"cascades are the project's: choose them in Project Settings") && panelContext.Shell)
		{
			panelContext.Shell->ShowProjectSettings(std::string(RendererQuality::c_SectionId));
		}
	}

	void InspectorPanel::DrawReflectionsQuality(EditorPanelContext& panelContext, std::span<const Entity> entities)
	{
		// What the Scene view's latest frame drew with where that is not the project's quality (a preset of the view's own, or the game's
		// through the scene's camera), else the project's: a view that follows it may be hidden and not have drawn since it changed.
		EditorContext& context = panelContext.Context;
		const RendererQualitySettings& project = RendererQuality::GetProjectQuality();
		const ViewportRenderer* renderer = context.GetViewport().FindRenderer();
		const bool ownQuality = renderer && renderer->GetStats().Rendered
			&& (renderer->GetRenderStamp().FromScene || context.GetViewport().GetSettings().Quality != ViewportQuality::Project);
		const SceneRendererStats* stats = ownQuality ? &renderer->GetStats() : nullptr;
		const RendererQualitySettings& drawn = stats ? stats->Quality : project;
		ReflectionsLine line;
		line.Asks = std::any_of(entities.begin(), entities.end(), [](Entity entity)
			{ return entity.HasComponent<PostProcessComponent>() && entity.GetComponent<PostProcessComponent>().ScreenSpaceReflections; });
		line.Mode = static_cast<int32_t>(drawn.Reflections);
		line.Rays = Renderer::IsInitialized() && Renderer::GetGraphicsDevice().GetInfo().SupportsRayQuery;
		line.DrawnPreset = stats ? static_cast<int32_t>(stats->Quality.Preset) : -1;
		line.ProjectPreset = static_cast<int32_t>(project.Preset);
		if (!line.Matches(m_ReflectionsLine) || m_ReflectionsLine.Text.empty())
		{
			const char* projectName = RendererQuality::PresetToString(project.Preset);
			// Where the quality comes from: the project's, or the Scene view's own preset (or the game's) when it differs.
			const std::string source = stats && stats->Quality.Preset != project.Preset
				? fmt::format("the Scene view: {}; the project: {}", RendererQuality::PresetToString(stats->Quality.Preset), projectName)
				: fmt::format("Graphics Quality: {}", projectName);
			if (!line.Asks)
			{
				line.Text = "No reflections of what stands around: Reflections is off";
			}
			else
			{
				switch (drawn.Reflections)
				{
					case ReflectionsQuality::Off:
						line.Text = fmt::format("Screen-space reflections: none ({}, Reflections Off)", source);
						break;
					case ReflectionsQuality::Checkerboard:
						line.Text = fmt::format("Screen-space reflections: half resolution, only with TAA ({})", source);
						break;
					case ReflectionsQuality::Spatial:
						line.Text = fmt::format("Screen-space reflections: every pixel, with any anti-aliasing ({})", source);
						break;
					case ReflectionsQuality::SpatialHigh:
						line.Text = fmt::format("Screen-space reflections: every pixel, longer rays, with any anti-aliasing ({})", source);
						break;
					case ReflectionsQuality::Traced:
					case ReflectionsQuality::TracedHigh:
						if (line.Rays)
						{
							line.Text = fmt::format("Reflections: rays through the scene{} ({}). Reflections Max Roughness changes nothing here",
								drawn.Reflections == ReflectionsQuality::TracedHigh ? ", from every surface" : "", source);
						}
						else
						{
							line.Text = fmt::format("Screen-space reflections: every pixel, in place of rays ({}). {}", source, Renderer::IsInitialized()
								? Renderer::GetGraphicsDevice().GetInfo().RayQueryUnavailable : std::string("No graphics device"));
						}
						break;
				}
			}
			m_ReflectionsLine = std::move(line);
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(m_ReflectionsLine.Text.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("Inspector.PostProcess.ReflectionsQuality", true, 0, m_ReflectionsLine.Text);
		if (UI::LinkButton("Inspector.PostProcess.ReflectionsQuality.Open", "Graphics Quality", Icons::ExternalLink, "How "
			"reflections are traced is the project's Reflections row: choose it in Project Settings") && panelContext.Shell)
		{
			panelContext.Shell->ShowProjectSettings(std::string(RendererQuality::c_SectionId));
		}
	}

	void InspectorPanel::DrawGraphicsQualityLink(EditorPanelContext& panelContext)
	{
		const char* preset = RendererQuality::PresetToString(RendererQuality::GetProjectQuality().Preset);
		ImGui::AlignTextToFramePadding();
		ImGui::Text("Graphics quality: %s", preset);
		UI::ItemProbe::Record("Inspector.GraphicsQuality", true, 0, preset);
		ImGui::SameLine();
		if (UI::LinkButton("Inspector.GraphicsQuality.Open", "Project Settings", Icons::ExternalLink, "The rendering quality of the project's games "
			"and of the editor's views: presets and what each costs") && panelContext.Shell)
		{
			panelContext.Shell->ShowProjectSettings(std::string(RendererQuality::c_SectionId));
		}
	}

	void InspectorPanel::DrawRoomHaze(EditorPanelContext& panelContext, std::span<const Entity> entities)
	{
		const RoomHazeWatch& haze = panelContext.Context.GetRoomHaze();
		std::vector<std::string> names;
		std::vector<UUID> rooms;
		for (const Entity entity : entities)
		{
			if (!haze.Contains(entity.GetUUID()))
				continue;
			names.push_back(entity.GetName());
			rooms.push_back(entity.GetUUID());
		}
		if (rooms.empty())
			return;
		const std::string text = RoomHaze::Describe(haze.GetAir(), names);
		ImGui::TextColored(UI::GetThemeColors().Info, "%s", Icons::Haze);
		ImGui::SameLine();
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(text.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("Inspector.ReflectionProbe.Haze", true, 0, text);
		const bool playing = panelContext.Context.IsPlaying();
		if (UI::ToolbarButton("Inspector.ReflectionProbe.KeepHazeOut", Icons::Haze, "Keep It Out", playing ? "Stop playing to change the edited scene"
			: "Turn on Room: the haze and fog outside stop at the box's faces (one undo step). Bake afterwards", UI::ButtonStyle { .Enabled = !playing, .Primary = true }))
			EditorActions::KeepHazeOut(panelContext.Context, panelContext.Commands, rooms);
	}

	void InspectorPanel::DrawReflectionProbeBake(EditorPanelContext& panelContext, std::span<const Entity> entities)
	{
		DrawRoomHaze(panelContext, entities);
		// Baking renders and writes from the edited scene: not while playing (lighting.bakeProbes refuses it too), nor while a bake
		// of these probes runs (it refuses that too: its result would be overwritten). The running bake shows its progress.
		const bool playing = panelContext.Context.IsPlaying();
		std::optional<ProbeBake::BakeProgress> running;
		for (const Entity entity : entities)
		{
			if (!running)
				running = ProbeBake::FindRunningBake(entity.GetUUID());
		}
		// A room 0.10 fitted and baked has Room off, and a bake gives no light by place without it: the line names Room then.
		// Where the haze still fills it, the hint above turns Room on first.
		const RoomHazeWatch& rooms = panelContext.Context.GetRoomHaze();
		bool stale = false;
		bool needsRoom = false;
		for (const Entity entity : entities)
		{
			const ReflectionProbeComponent& probe = entity.GetComponent<ReflectionProbeComponent>();
			const UUID id = entity.GetUUID();
			stale = stale || ProbeBake::LacksRoomLight(probe);
			needsRoom = needsRoom || (!probe.Room && ProbeBake::IsLitByMiddle(probe) && rooms.IsClosedRoom(id) && !rooms.Contains(id));
		}
		if ((stale || needsRoom) && !running)
		{
			const char* text = needsRoom ? "Baked before 0.11: turn on Room and bake again" : "Baked before 0.11: bake again";
			ImGui::TextColored(UI::GetThemeColors().Info, "%s", Icons::Aperture);
			ImGui::SameLine();
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(text);
			ImGui::PopTextWrapPos();
			UI::ItemTooltip(needsRoom ? "This closed room has no Room Light, so every wall is lit like the room's middle. With Room on, Bake "
				"gives each wall the light of where it stands. Fit to Room does both"
				: "This bake has no Room Light (it was made before 0.11, or before Room and Box Projection were on), so every wall is "
				"lit like the room's middle. Bake gives each wall the light of where it stands");
			UI::ItemProbe::Record("Inspector.ReflectionProbe.Stale", true, 0, text);
		}
		const char* busy = playing ? "Stop playing to bake: the bake renders the edited scene" : "Baking: wait until the bake finishes";
		ImGui::BeginDisabled(playing || running.has_value());
		const nlohmann::json probes = ToJson(entities);
		// Fit to Room fits one probe's box to the room around it (lighting.fitProbe), then bakes it until settled.
		if (entities.size() == 1)
		{
			const char* fitTooltip = playing || running ? busy
				: "Fit the box to the closed room the probe stands in (its faces at the far sides of the walls, the floor slab and the "
				  "ceiling, the probe at the box's center, a blend within the walls; one undo step), then bake it until its light settles "
				  "(one more). Turns on Room: outdoor haze and fog stay outside";
			if (UI::ToolbarButton("Inspector.ReflectionProbe.Fit", Icons::ScanBox, "Fit to Room", fitTooltip)
				&& !RunEditorCommand(panelContext.Context, panelContext.Commands, "lighting.fitProbe", { { "entity", probes.front() } }).is_null())
			{
				RunEditorCommandDeferred(panelContext.Runner, panelContext.Context, panelContext.Commands, "lighting.bakeProbes",
					{ { "entities", probes }, { "untilSettled", true } });
			}
			ImGui::SameLine();
		}
		// Bake: until the light settles, what a room needs; Bake once: a single bake, which adds one bounce.
		const char* settleTooltip = playing || running ? busy
			: "Bake again and again, each bake lighting the next, until the capture changes by less than 1% (three to eight bakes for a "
			  "fitted room, twelve at most): the light of the room settles. Only the last bake is written; one undo step";
		if (UI::ToolbarButton("Inspector.ReflectionProbe.Bake", Icons::Aperture, "Bake", settleTooltip))
		{
			RunEditorCommandDeferred(panelContext.Runner, panelContext.Context, panelContext.Commands, "lighting.bakeProbes",
				{ { "entities", probes }, { "untilSettled", true } });
		}
		ImGui::SameLine();
		const char* onceTooltip = playing || running ? busy
			: "Bake once: render what the probe sees, its current capture included, into a new HDR texture and make it the Capture (one "
			  "undo step; the earlier bake's file goes to the trash). In a room one bake adds one bounce of light: use Bake";
		if (UI::ToolbarButton("Inspector.ReflectionProbe.BakeOnce", Icons::Repeat, "Bake once", onceTooltip))
			RunEditorCommandDeferred(panelContext.Runner, panelContext.Context, panelContext.Commands, "lighting.bakeProbes", { { "entities", probes } });
		ImGui::EndDisabled();
		if (running)
		{
			const std::string progress = running->MaxBakes > 1 ? fmt::format("Baking {} of up to {}...", running->Bake, running->MaxBakes) : std::string("Baking...");
			ImGui::TextDisabled("%s", progress.c_str());
			UI::ItemProbe::Record("Inspector.ReflectionProbe.Progress");
		}
	}

	void InspectorPanel::DrawNavMeshSurfaceBake(EditorPanelContext& panelContext, Entity entity)
	{
		EditorContext& context = panelContext.Context;
		EditorNavMesh& navMesh = context.GetNavMesh();
		// Baking reads and writes the edited scene: not while playing, nor while a bake runs (navigation.bake refuses both).
		const bool playing = context.IsPlaying();
		const bool baking = navMesh.IsBaking();
		ImGui::BeginDisabled(playing || baking);
		const char* tooltip = playing ? "Stop playing to bake: the bake reads the edited scene"
			: baking ? "Baking: wait until the bake finishes"
			: "Bake the walkable surface of the scene's static colliders for this surface's agent into its navigation mesh (in the "
			  "background; the first bake makes the asset next to the scene, one undo step)";
		if (UI::ToolbarButton("Inspector.NavMeshSurface.Bake", Icons::Footprints, "Bake", tooltip))
			RunEditorCommandDeferred(panelContext.Runner, context, panelContext.Commands, "navigation.bake", { { "entity", UUIDToJson(entity.GetUUID()) },
				{ "scope", "stale" } });
		ImGui::EndDisabled();

		// The status: what the asset holds (a request a frame, as everything used), the last bake's time and warnings.
		const NavMeshSurfaceComponent& surface = entity.GetComponent<NavMeshSurfaceComponent>();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		std::string status;
		bool stale = false;
		uint32_t changedDoors = 0;
		if (navMesh.GetBakingSurface() == entity.GetUUID())
			status = "Baking...";
		else if (!surface.NavMesh.IsValid())
			status = "Not baked yet";
		else if (AssetManagerBase* manager = entity.GetScene()->GetAssetManager())
		{
			const Ref<NavMeshAsset> asset = manager->GetAsset<NavMeshAsset>(surface.NavMesh);
			if (!asset)
				status = manager->GetAssetState(surface.NavMesh) == AssetState::Failed ? "The navigation mesh could not be loaded" : "Loading...";
			else
			{
				const size_t tiles = asset->Tiles.size();
				const uint32_t polygons = asset->GetPolygonCount();
				status = fmt::format("{} {}, {} {}", tiles, tiles == 1 ? "tile" : "tiles", polygons, polygons == 1 ? "polygon" : "polygons");
				if (const NavMeshBakeReport* report = navMesh.FindLastBake(entity.GetUUID()))
				{
					const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - report->When).count();
					status += seconds < 60 ? fmt::format(", baked {} s ago", seconds) : fmt::format(", baked {} min ago", seconds / 60);
				}
				stale = !(asset->Settings == surface.GetBuildSettings());
				// Not while playing, when doors swing. Looked at a few times a second, since it goes over the scene's doors.
				const auto now = std::chrono::steady_clock::now();
				if (playing)
					m_ChangedDoors = {};
				else if (asset != m_ChangedDoors.NavMesh.lock() || entity.GetUUID() != m_ChangedDoors.Surface || now >= m_ChangedDoors.Next)
					m_ChangedDoors = { asset, entity.GetUUID(), CountChangedNavDoors(*entity.GetScene(), entity, *asset), now + std::chrono::milliseconds(250) };
				changedDoors = m_ChangedDoors.Count;
			}
		}
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::TextDisabled("%s", status.c_str());
		UI::ItemProbe::Record("Inspector.NavMeshSurface.Status", true, 0, status);
		if (stale)
		{
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(colors.Warning, "The settings changed since the bake: bake again");
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record("Inspector.NavMeshSurface.Stale");
		}
		if (changedDoors > 0)
		{
			const std::string changed = fmt::format("{} {} changed since the bake: bake again", changedDoors, changedDoors == 1 ? "door" : "doors");
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(colors.Warning, "%s", changed.c_str());
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record("Inspector.NavMeshSurface.ChangedDoors", true, 0, changed);
		}
		// A scene has one surface: another one's bake is not what agents walk on.
		const Entity used = FindNavMeshSurface(*entity.GetScene());
		if (used && used != entity)
		{
			const std::string unused = fmt::format("Not used: the scene uses '{}' (a scene has one surface: the active one of the lowest ID)", used.GetName());
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(colors.Warning, "%s", unused.c_str());
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record("Inspector.NavMeshSurface.Unused", true, 0, unused);
		}
		if (const NavMeshBakeReport* report = navMesh.FindLastBake(entity.GetUUID()))
		{
			ImGui::PushTextWrapPos(0.0f);
			for (const std::string& warning : report->Warnings)
				ImGui::TextColored(colors.Warning, "%s", warning.c_str());
			ImGui::PopTextWrapPos();
		}
	}

	void InspectorPanel::DrawNavDoorStatus(EditorPanelContext& panelContext, Entity entity)
	{
		EditorContext& context = panelContext.Context;
		const NavDoorReport report = DescribeNavDoor(context, *entity.GetScene(), entity);
		if (UI::ToolbarButton("Inspector.NavDoor.Fit", Icons::ScanBox, "Fit", "Fit the box to the door: to its mesh, else its colliders, or those of the entities below it. "
			"Where the door is narrower than its doorway, widen Size. Bake again after it"))
			RunEditorCommand(context, panelContext.Commands, "navigation.fitDoor", { { "entity", UUIDToJson(entity.GetUUID()) } });
		if (report.NeedsBake)
		{
			// The surface's Bake, here where the need for it shows.
			const bool playing = context.IsPlaying();
			const bool baking = context.GetNavMesh().IsBaking();
			ImGui::SameLine();
			ImGui::BeginDisabled(playing || baking);
			if (UI::ToolbarButton("Inspector.NavDoor.Bake", Icons::Footprints, "Bake", playing ? "Stop playing to bake: the bake reads the edited scene"
				: baking ? "Baking: wait until the bake finishes" : "Bake the scene's navigation mesh again (its NavMesh Surface's Bake), in the background"))
				RunEditorCommandDeferred(panelContext.Runner, context, panelContext.Commands, "navigation.bake", { { "scope", "stale" } });
			ImGui::EndDisabled();
		}
		ImGui::PushTextWrapPos(0.0f);
		if (report.Problem)
			ImGui::TextColored(UI::GetThemeColors().Warning, "%s", report.Text.c_str());
		else
			ImGui::TextDisabled("%s", report.Text.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("Inspector.NavDoor.Status", true, 0, report.Text);
	}

	void InspectorPanel::DrawPlanarReflectionStatus(EditorPanelContext& panelContext, Entity entity)
	{
		EditorContext& context = panelContext.Context;
		const PlanarReflectionWatch::Status& status = m_PlanarReflection.Update(context, entity, ImGui::GetTime());
		const bool playing = context.IsPlaying();
		UI::ButtonStyle style;
		style.Enabled = !playing;
		ImGui::PushTextWrapPos(0.0f);
		if (!status.Surface.empty())
		{
			ImGui::TextColored(UI::GetThemeColors().Warning, "%s", status.Surface.c_str());
			UI::ItemProbe::Record("Inspector.PlanarReflection.Surface", true, 0, status.Surface);
		}
		if (!status.State.empty())
		{
			ImGui::TextUnformatted(status.State.c_str());
			UI::ItemProbe::Record("Inspector.PlanarReflection.State", true, 0, status.State);
		}
		if (!status.Hint.empty())
		{
			ImGui::TextDisabled("%s", status.Hint.c_str());
			UI::ItemProbe::Record("Inspector.PlanarReflection.Hint", true, 0, status.Hint);
		}
		if (!status.Cost.empty())
		{
			ImGui::TextColored(UI::GetThemeColors().Warning, "%s", status.Cost.c_str());
			UI::ItemProbe::Record("Inspector.PlanarReflection.Cost", true, 0, status.Cost);
		}
		ImGui::PopTextWrapPos();
		if (UI::ToolbarButton("Inspector.PlanarReflection.Fit", Icons::ScanBox, "Fit to Surface", playing ? "Stop playing to fit it: this changes the edited scene"
			: "Lay it on the surface it stands at and make it as large as that surface's flat face. A mirror under its surface moves and scales with it: "
			  "fit again when the surface's shape changed, or when it stands elsewhere", style))
		{
			RunEditorCommandDeferred(panelContext.Runner, context, panelContext.Commands, "lighting.fitPlanarReflection", { { "entity", UUIDToJson(entity.GetUUID()) } });
		}
		// A material that mirrors, one click away, where it can take the surface's place whole. The report may be older than the scene.
		const Entity surface = status.OfferMirror ? entity.GetScene()->GetEntityByUUID(status.SurfaceReport.Surface) : Entity();
		if (surface && surface.HasComponent<MeshRendererComponent>())
		{
			// The next step while the surface is too rough, and only a choice after that.
			UI::ButtonStyle mirrorStyle = style;
			mirrorStyle.Active = !status.Surface.empty();
			if (UI::ToolbarButton("Inspector.PlanarReflection.UseMirror", Icons::MirrorRectangular, "Use Mirror Material", playing ? "Stop playing to change the material"
				: "Give the surface the built-in Mirror material, a perfect mirror. Its own material stays in the project", mirrorStyle))
			{
				RunEditorCommand(context, panelContext.Commands, "component.set", { { "entity", UUIDToJson(surface.GetUUID()) }, { "component", "MeshRenderer" },
					{ "values", { { "Material", UUIDToJson(BuiltinAssets::MirrorMaterial) } } } });
			}
		}
		if (status.OfferQuality)
			DrawPlanarQualityLink(panelContext, "Inspector.PlanarReflection.Quality");
		ImGui::Spacing();
	}

	void InspectorPanel::DrawPlanarQualityLink(EditorPanelContext& panelContext, const char* id)
	{
		if (UI::LinkButton(id, "Graphics Quality", Icons::ExternalLink, "How many planar reflections are drawn is the project's Planar Reflections row: choose "
			"it in Project Settings") && panelContext.Shell)
		{
			panelContext.Shell->ShowProjectSettings(std::string(RendererQuality::c_SectionId), "PlanarReflections");
		}
	}

	void InspectorPanel::DrawMirrorStatus(EditorPanelContext& panelContext, Entity reflection)
	{
		const PlanarReflectionWatch::Status& status = m_PlanarReflection.Update(panelContext.Context, reflection, ImGui::GetTime());
		if (status.State.empty() && status.Surface.empty())
			return;
		const std::string text = fmt::format("{}  Its reflection: {}", Icons::MirrorRectangular, status.Surface.empty() ? status.State : status.Surface);
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(text.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("Inspector.Mirror.State", true, 0, text);
		if (status.OfferQuality)
		{
			DrawPlanarQualityLink(panelContext, "Inspector.Mirror.Quality");
			ImGui::SameLine();
		}
		if (UI::LinkButton("Inspector.Mirror.Select", "Select It", Icons::MousePointerClick, "Selects the Planar Reflection under this surface: its Priority, its Resolution and more"))
			panelContext.Context.Select(reflection.GetUUID());
	}

	void InspectorPanel::DrawNavAgentStatus(Entity entity)
	{
		// Agents walk only while the game plays (the Navigation system's service is there then).
		Scene& scene = *entity.GetScene();
		INavAgentControl* agents = scene.GetService<INavAgentControl>();
		if (!agents)
			return;
		const std::optional<NavAgentState> state = agents->GetState(entity);
		const auto nameOf = [&scene](UUID id)
		{
			const Entity door = scene.GetEntityByUUID(id);
			return door ? door.GetName() : id.ToString();
		};
		std::string status;
		// A problem says what to do about it.
		bool problem = false;
		if (!state)
			status = "Not steered: the agent is disabled or its entity is inactive";
		else
		{
			switch (state->Status)
			{
				case NavAgentStatus::Idle:
					status = "Idle: no destination (give it a Target, or a script calls SetDestination)";
					break;
				case NavAgentStatus::Pending:
				{
					problem = true;
					const Entity surface = FindNavMeshSurface(scene);
					INavigationQueries* queries = scene.GetService<INavigationQueries>();
					const glm::vec3 position(scene.GetWorldTransform(entity)[3]);
					if (!surface)
						status = "Waiting: the scene has no NavMesh Surface (Create > Navigation > Surface, then Bake)";
					else if (!surface.GetComponent<NavMeshSurfaceComponent>().NavMesh.IsValid())
						status = fmt::format("Waiting: the navigation mesh is not baked (select '{}' and click Bake)", surface.GetName());
					else if (state->OffMesh)
						status = "Waiting: it is not on the navigation mesh (move it onto the walkable surface the NavMesh overlay shows)";
					else if (queries && !queries->IsReadyAround(position, 0.0f))
						status = "Waiting: the navigation mesh is loading";
					else
					{
						problem = false;
						status = "Planning its path";
					}
					break;
				}
				case NavAgentStatus::Moving:
					status = state->Door.IsValid() ? fmt::format("Moving: {:.1f} m to go to the shut door '{}'", state->RemainingDistance, nameOf(state->Door))
						: fmt::format("Moving: {:.1f} m to go", state->RemainingDistance);
					break;
				case NavAgentStatus::Waiting:
					problem = true;
					status = fmt::format("Waiting at the shut door '{}': there is no other way. It walks on when the door's Nav Door is Open", nameOf(state->Door));
					break;
				case NavAgentStatus::Arrived:
					status = "Arrived";
					break;
				case NavAgentStatus::NoPath:
					problem = true;
					status = "No path: the destination cannot be reached from here, or the way was blocked (it went as near as it could)";
					break;
				case NavAgentStatus::Stopped:
					status = "Stopped: a script stopped it (Resume walks on)";
					break;
			}
		}
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::PushTextWrapPos(0.0f);
		if (problem)
			ImGui::TextColored(colors.Warning, "%s", status.c_str());
		else
			ImGui::TextDisabled("%s", status.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("Inspector.NavAgent.Status", true, 0, status);
	}

	void InspectorPanel::DrawSky(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		Scene& scene = *context.GetActiveScene();
		// The sky the renderer uses: the first active sky light.
		Entity sky;
		for (auto [entity, light, world] : scene.GetRegistry().view<SkyLightComponent, WorldTransformComponent>().each())
		{
			if (world.ActiveInHierarchy)
			{
				sky = Entity(entity, &scene);
				break;
			}
		}
		if (!UI::SectionHeader("Inspector.Sky", GetSkyHeader(), ImGuiTreeNodeFlags_None, DescribeSky(sky)))
			return;
		if (!sky)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextWrapped("The scene has no sky light: only its lights light it, and the background is black.");
			ImGui::PopStyleColor();
			// The scene stays shown (nothing is selected): the new sky appears here.
			if (UI::ToolbarButton("Inspector.AddSky", Icons::CloudSun, "Add Procedural Sky", "Create an entity with a procedural sky light"))
				RunEditorCommand(context, commands, "entity.create", { { "name", "Sky" }, { "components", { { "SkyLight", { { "Source", "Procedural" } } } } } });
		}
		else
		{
			ImGui::AlignTextToFramePadding();
			ImGui::TextColored(colors.TextSecondary, "From '%s'", sky.GetName().c_str());
			ImGui::SameLine();
			if (UI::ToolbarButton("Inspector.SelectSky", Icons::MousePointerClick, "Select", "Select the entity that holds the sky"))
			{
				context.Select(sky.GetUUID());
				return;
			}
			if (const ComponentInfo* info = ComponentRegistry::Find<SkyLightComponent>())
			{
				const Entity entities[] = { sky };
				ImGui::PushID("Sky");
				DrawProperties(context, commands, entities, *info, nullptr);
				ImGui::PopID();
			}
			// A map's sun becomes the scene's directional light, then leaves the map so that it does not light the scene twice: two
			// commands with their own meanings (lighting.extractSun, then asset.setImportSettings with RemoveSun once the light is in),
			// and one undo step, as the button is one.
			const SkyLightComponent& skyLight = sky.GetComponent<SkyLightComponent>();
			if (skyLight.Source == SkyLightSource::EnvironmentMap && skyLight.EnvironmentMap.IsValid())
			{
				const bool playing = context.IsPlaying();
				ImGui::BeginDisabled(playing);
				if (UI::ToolbarButton("Inspector.ExtractSun", Icons::Sun, "Extract Sun", playing ? "Stop playing to extract the sun: it writes the edited scene's light"
						: "Make the scene's directional light the map's sun (its direction, color and brightness), then paint the sun out of the map "
						  "(the map's Remove Sun) so that it does not light the scene twice"))
				{
					EditorCommandRunner& runner = panelContext.Runner;
					const AssetHandle map = skyLight.EnvironmentMap;
					runner.Run(context, commands, "lighting.extractSun", { { "sky", UUIDToJson(sky.GetUUID()) } },
						[&runner, &context, &commands, map](const EditorCommandResult& result)
						{
							if (result.Success)
							{
								// The light's step, when there was something to change: the latest one, recorded right before this is told.
								UndoStack& history = context.GetUndoStack();
								const uint64_t light = result.Value.value("changed", false) ? history.GetLatestSerial() : 0;
								RunEditorCommandDeferred(runner, context, commands, "asset.setImportSettings",
									{ { "asset", UUIDToJson(map) }, { "settings", { { "RemoveSun", true } } } });
								// The map's step is recorded by now (its import goes on), unless its sun was gone already.
								if (light != 0 && history.GetLatestSerial() != light)
									history.CombineLatest(light, "Extract Sun");
							}
							else if (result.ErrorKind != EditorCommandError::Cancelled)
							{
								ST_ERROR("lighting.extractSun: {}", result.Error);
							}
						}, CommandOrigin { CommandSource::UI });
				}
				ImGui::EndDisabled();
			}
		}
		// The sun and sky presets (lighting.applySkyPreset: the sky light and the sun with real values, one undo step; it makes
		// the sky and the sun the scene lacks). While playing they change the running copy, as every component edit does.
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.TextSecondary, "Presets");
		struct PresetButton
		{
			const char* Id;
			const char* Icon;
			const char* Label;
			const char* Preset;
			const char* Tooltip;
		};
		constexpr PresetButton c_PresetButtons[] = {
			{ "Inspector.SkyPreset.Clear", Icons::Sun, "Clear", "Clear", "The physical atmosphere and a 120,000 lux sun 40 degrees up: sunny, deep blue shadows" },
			{ "Inspector.SkyPreset.Hazy", Icons::Haze, "Hazy", "Hazy", "Thicker air and the sun 35 degrees up: a paler sky and softer contrast" },
			{ "Inspector.SkyPreset.Overcast", Icons::Cloud, "Overcast", "Overcast", "An even gray sky of about 7,700 lux and a faint, very soft sun" },
			{ "Inspector.SkyPreset.GoldenHour", Icons::Sunset, "Golden Hour", "GoldenHour", "The sun 6 degrees up: warm light and long shadows" }
		};
		for (const PresetButton& button : c_PresetButtons)
		{
			// The row wraps where the Inspector is too narrow for it: a button past its right edge could not be clicked.
			ImGui::SameLine();
			if (ImGui::GetContentRegionAvail().x < UI::GetToolbarButtonWidth(button.Icon, button.Label))
				ImGui::NewLine();
			if (UI::ToolbarButton(button.Id, button.Icon, button.Label, button.Tooltip))
			{
				nlohmann::json parameters = { { "preset", button.Preset } };
				if (sky)
					parameters["sky"] = UUIDToJson(sky.GetUUID());
				RunEditorCommand(context, commands, "lighting.applySkyPreset", parameters);
			}
		}
		// The fog the sky lights, offered here while the scene has none; the entity that holds it edits it.
		if (!SceneRenderer::FindHeightFog(scene)
			&& UI::ToolbarButton("Inspector.AddHeightFog", Icons::CloudFog, "Add Height Fog", "Create an entity with height fog: fog that thickens toward the ground"))
			RunEditorCommand(context, commands, "entity.create", { { "name", "Height Fog" }, { "components", { { "HeightFog", nlohmann::json::object() } } } });
		// The scene's reflection probes, all baked at once (the probe's own section bakes one).
		if (!scene.GetRegistry().view<ReflectionProbeComponent>().empty())
		{
			const bool playing = context.IsPlaying();
			ImGui::BeginDisabled(playing);
			if (UI::ToolbarButton("Inspector.BakeProbes", Icons::Aperture, "Bake Reflection Probes", playing ? "Stop playing to bake: the bake renders the edited scene"
					: "Bake every active reflection probe until its light settles (after the sky or the lamps changed; one undo step)"))
				RunEditorCommandDeferred(panelContext.Runner, context, commands, "lighting.bakeProbes", { { "untilSettled", true } });
			ImGui::EndDisabled();
		}
	}

}
