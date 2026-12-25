#pragma once

#include "Editor/PropertyEdit.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/MaterialEditor.h"
#include "UI/PropertyWidgets.h"
#include "UI/TransformDimensions.h"

#include <Strata/Core/UUID.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorContext;
	class NavMeshAsset;

	namespace UI
	{
		struct ComponentDrawResult;
	}

	// The selected entities, drawn from component reflection: every registered component is editable without inspector code
	// of its own.
	// - A header with the entity's icon, its name (renamed in place), its active toggle and its ID (with a copy button); for
	//   several entities their count and a shared active toggle.
	// - One section per component that every selected entity has. Property edits are undoable and merge while a value is
	//   dragged; with several entities one edit changes all of them in one step, values that differ show as mixed, and only
	//   the components (axes) an edit changes are written. Vectors and rotations have axis labels that reset their axis.
	//   A section's menu (its ... button or a right click on its header) has Reset, Copy Values and Paste Values (through
	//   the clipboard, component.set: one step for all entities) for components with settable properties, and Remove,
	//   which components the engine adds do not offer; a prefab link, with neither, has no menu.
	// - The mesh renderer's material: New Material (material.create, then component.set) and the material's properties in
	//   place (shared by every entity that uses it, see MaterialEditor).
	// - The Script component has its own drawer: the attached script classes with their fields (from the loaded module).
	// - With nothing selected: the scene's settings (scene.setSettings, one step per edit) and its active sky.
	// - While playing, a banner says that scene changes are discarded when play stops and asset edits stay.
	class InspectorPanel : public EditorPanel
	{
	public:
		void OnImGuiRender(EditorPanelContext& context) override;
		void OnHidden(EditorPanelContext& context) override;
		// How often the Overrides menu walked an instance for its rows (tests): once per list, not per frame.
		uint64_t GetOverrideRowsBuildCount() const { return m_OverrideRowsBuilds; }
		// The Dimensions rows under the Transform (their anchors and measured sizes: tests).
		TransformDimensions& GetDimensions() { return m_Dimensions; }
	private:
		// The selected entities' components, or the scene's settings with nothing selected.
		// A single selected entity of a prefab instance: its prefab entity id, its instance's overrides and whether the prefab is
		// an imported model (which is never applied to).
		// Copies: commands the Inspector runs while it draws may move or remake the instance's components.
		struct PrefabView
		{
			UUID Root = UUID::Null();
			UUID SceneEntity = UUID::Null();
			UUID PrefabEntity = UUID::Null();
			AssetHandle Prefab = UUID::Null();
			std::vector<PrefabOverride> Overrides;
			bool Model = false;

			bool IsOverridden(std::string_view component, std::string_view property = {}) const;
		};
		std::optional<PrefabView> FindPrefabView(std::span<const Entity> entities) const;
		// prefab.apply and prefab.revert chosen in the Inspector's menus run once the selection is drawn: they can remake the
		// instance's entities, which the rest of the frame's drawing still reads.
		void SchedulePrefabCommand(std::string name, nlohmann::json parameters);

		void DrawSelection(EditorPanelContext& panelContext);
		void DrawHeader(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities);
		// The world cell (or the persistent scene) the entity belongs to, while the edited scene is a world.
		static void DrawCellLine(EditorContext& context, const Scene& scene, Entity entity);
		// Under the header for an entity of a prefab instance: the prefab (a click inspects it), Select (the instance's root),
		// Open (the prefab in the Asset tab and the Content Browser) and the Overrides menu (Apply All, Revert All, each
		// override).
		void DrawPrefabBar(EditorPanelContext& panelContext, const PrefabView& view);
		void DrawComponent(EditorPanelContext& panelContext, std::span<const Entity> entities, const ComponentInfo& info, const PrefabView* prefab);
		void DrawComponentMenu(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, std::span<const Entity> entities,
			const ComponentInfo& info, const PrefabView* prefab);
		// A notice and an Add button for each component the shown one requires that some of the entities lack.
		void DrawMissingRequirements(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities,
			const ComponentInfo& info);
		// The right-click menu of the label drawn last, a row that edits the overridden `properties`: Apply to Prefab (not to a
		// model) and Revert of each, recorded under "<probeKey>.Apply" and "<probeKey>.Revert" (".<property>" after them with
		// several). The generic rows and the component drawers' rows share it.
		void DrawPropertyOverrideMenu(const PrefabView& prefab, const ComponentInfo& info, std::span<const std::string_view> properties,
			std::string_view probeKey);
		// The override menu's items alone (DrawPropertyOverrideMenu), for a menu that holds others.
		void DrawPropertyOverrideItems(const PrefabView& prefab, const ComponentInfo& info, std::span<const std::string_view> properties,
			std::string_view probeKey);
		// The menu a right-click on a generic row's label or value opens (opened under the property's name with
		// OpenFieldMenu): Copy (the value the row shows), Paste (a value copied from a property of the same type) and Reset to
		// Default, each one undo step for every selected entity, then Apply to Prefab and Revert while the property is an
		// override. Recorded under "<probeKey>.Copy", ".Paste" and ".Reset".
		void DrawFieldMenu(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
			const PropertyValue& shown, bool mixed, const PropertyValue* defaultValue, bool editable, const PrefabView* overriddenIn, const std::string& probeKey);
		// While a row is hovered (and no field types or drags): the field menu's items on their keys (KeymapActions::c_FieldCopy,
		// c_FieldPaste and c_FieldReset: Blender's Ctrl+C, Ctrl+V and Backspace over a button), routed ahead of the focused
		// panel, so the Scene view never copies or pastes the selection while the mouse is on a field.
		void HandleFieldShortcuts(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
			const PropertyValue& shown, bool mixed, const PropertyValue* defaultValue, bool editable);
		// Sets a property to the same whole value on every entity, as one undo step (the field menu and its keys).
		void SetFieldValue(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
			const PropertyValue& value);
		// The generic rows of a component's properties, without those a component drawer showed (`drawn`); a property with a
		// property drawer (UI::PropertyDrawers) draws its value through it. Properties without a section come first, then each
		// section (PropertyInfo::Section) under its heading, in the order of its first property; a heading only over drawn rows.
		void DrawProperties(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
			const PrefabView* prefab, const UI::ComponentDrawResult* drawn = nullptr);
		// One row of DrawProperties.
		void DrawPropertyRow(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
			const PrefabView* prefab, size_t index);
		// A component's properties grouped by section, made once per component type (the registry is frozen).
		struct PropertyGroup
		{
			std::string Section;  // Empty: the properties without a section (no heading)
			std::string ProbeKey; // "Inspector.<Component>.Section.<Section>"
			std::vector<size_t> Properties;
		};
		const std::vector<PropertyGroup>& GetPropertyGroups(const ComponentInfo& info);
		// Under the Directional Light's properties: the shadow maps the Scene view draws it with and the quality they come
		// from (the project's Graphics Quality, the view's own preset, or through the scene's camera the game's: the player's
		// choice while playing), none while no inspected light casts shadows; with a link to the page.
		void DrawSunShadowQuality(EditorPanelContext& panelContext, std::span<const Entity> entities);
		// Under the Post Process's properties: how the screen-space reflections it asks for are traced, which the renderer's
		// quality decides, not the component (RendererQualitySettings::Reflections): the Scene view's latest frame's, else the
		// project's Graphics Quality; with a link to the page.
		void DrawReflectionsQuality(EditorPanelContext& panelContext, std::span<const Entity> entities);
		// With nothing selected: the project's Graphics Quality and a link to its page.
		void DrawGraphicsQualityLink(EditorPanelContext& panelContext);
		// Remembers the entities' own values as an edit of several of them in the running scene begins (m_RunningDrag), and gives
		// them back when it was a drag that is cancelled now. True when it did: there is nothing more to set.
		bool FollowRunningDrag(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
			const PropertyEditResult& result);
		// An edit of a rotation shared by several entities: continues the edit in progress, or begins one from the angles the
		// widget showed (RotationAnglesEdit keeps each entity's own angles through a drag).
		bool UpdateRotationEdit(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& property,
			const PropertyEditResult& result, std::string* outError);
		void DrawMaterialSection(EditorPanelContext& panelContext, std::span<const Entity> entities);
		// While the scene plays: what the entity's animator plays (state, time, blending) and its parameters, read-only.
		// Under an Animator without a controller: Make It Walk, when its skeleton's model came with clips.
		void DrawAnimatorStart(EditorPanelContext& panelContext, Entity entity);
		// Edit mode: what animated characters show while the scene does not play (the editor's edit pose).
		void DrawAnimatorEditPose(EditorContext& context, const EditorCommandRegistry& commands);
		void DrawAnimatorState(EditorContext& context, Entity entity);
		void DrawAddComponentPopup(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities);
		// The scripts of the entity: fields edited through the same undoable path as script.setField, scripts added and
		// removed through script.add/script.remove. Without a loaded module the stored overrides are shown read-only.
		// The entity's scripts and their fields; an instance's overridden fields are marked (PropertyLabelOptions::Overridden)
		// with Apply to Prefab and Revert on a right-click.
		void DrawScripts(EditorContext& context, const EditorCommandRegistry& commands, Entity entity, const PrefabView* prefab);
		void DrawSceneSettings(EditorPanelContext& panelContext);
		// The collision layers the scene runs with: how many the project names, and a link to their page in Project Settings.
		void DrawCollisionLayersLink(EditorPanelContext& panelContext);
		// The fixed rate the scene runs at, the project's or its own, and a link to the project's Timing page.
		void DrawFixedRateLink(EditorPanelContext& panelContext);
		void DrawSky(EditorPanelContext& panelContext);
		// The Problems panel's hint, with Keep It Out, for the selected probes whose rooms outdoor haze still fills (RoomHaze).
		void DrawRoomHaze(EditorPanelContext& panelContext, std::span<const Entity> entities);
		// The Bake button of reflection probes (lighting.bakeProbes for the selected ones).
		void DrawReflectionProbeBake(EditorPanelContext& panelContext, std::span<const Entity> entities);
		// The Bake button of a NavMesh Surface (navigation.bake), its status line and the last bake's warnings.
		void DrawNavMeshSurfaceBake(EditorPanelContext& panelContext, Entity entity);
		// A Nav Door's Fit button, what agents do at it now or what keeps it from working, and Bake where that is all it takes.
		void DrawNavDoorStatus(EditorPanelContext& panelContext, Entity entity);
		// While the game plays: a NavAgent's status, and for one that does not move, why and what to do.
		void DrawNavAgentStatus(Entity entity);
		// The values new components of the type have (what axis labels reset to), computed once per type.
		const std::vector<std::optional<PropertyValue>>& GetDefaults(const ComponentInfo& info);
		// Opens the field menu of a property (DrawFieldMenu) when the item drawn last (its label, or its value's group) was
		// right-clicked. Returns whether that item is hovered.
		static bool OpenFieldMenu(const PropertyInfo& property);
		static constexpr const char* c_FieldMenu = "FieldMenu";
	private:
		std::string m_ComponentFilter;
		// The header's name field: the text being typed for the entity it was started on.
		UUID m_NameEntity = UUID::Null();
		std::string m_NameText;
		// Scene settings being dragged: applied with one scene.setSettings when the drag ends.
		std::optional<SceneSettings> m_SettingsDraft;
		// The physics section's summary, formatted again only when the values it shows change, with what the project's fixed
		// rate makes of the scene's step: the reason its rows are inactive and the rate the link names.
		struct PhysicsSummary
		{
			glm::vec3 Gravity = glm::vec3(0.0f);
			float FixedTimestep = 0.0f;
			uint32_t ProjectRate = 0; // Scene::GetProjectFixedRate (0: the scene's own step)
			std::string Text;
			std::string InactiveReason; // Of the Fixed Timestep and Max Steps per Frame rows; empty without a project rate
			std::string RateText;       // The fixed rate link's text
		};
		std::optional<PhysicsSummary> m_PhysicsSummary;
		// The streaming section's summary, likewise.
		struct StreamingSummary
		{
			uint32_t MaxEntitiesInstantiatedPerFrame = 0;
			uint32_t MaxEntitiesDestroyedPerFrame = 0;
			std::string Text;
		};
		std::optional<StreamingSummary> m_StreamingSummary;
		std::unordered_map<const ComponentInfo*, std::vector<std::optional<PropertyValue>>> m_Defaults;
		std::unordered_map<const ComponentInfo*, std::vector<PropertyGroup>> m_PropertyGroups;
		// The sun's line, made again when what it says changes.
		struct SunShadowLine
		{
			// Where the numbers come from.
			enum class Kind : uint8_t
			{
				NoShadows, // No inspected light casts shadows
				Estimate,  // No frame of the Scene view yet: the project's quality resolved for Rows
				Project,   // The Scene view's frame at the project's Graphics Quality
				View,      // The Scene view's frame at a preset of its own (DrawnPreset)
				Game       // The Scene view's frame through the scene's camera at the game's quality, which GameSource set
			};
			Kind What = Kind::Estimate;
			uint32_t Cascades = 0;
			uint32_t Size = 0;
			uint32_t Rows = 0;
			int32_t DrawnPreset = -1;
			int32_t ProjectPreset = -1;
			int32_t GameSource = -1; // GameGraphicsSource of the game's preset
			std::string Text;

			bool Matches(const SunShadowLine& other) const
			{
				return What == other.What && Cascades == other.Cascades && Size == other.Size && Rows == other.Rows && DrawnPreset == other.DrawnPreset
					&& ProjectPreset == other.ProjectPreset && GameSource == other.GameSource;
			}
		};
		SunShadowLine m_SunShadowLine;
		// The Post Process's reflections line, made again when what it says changes.
		struct ReflectionsLine
		{
			bool Asks = false;              // An inspected Post Process turns screen-space reflections on
			int32_t Mode = -1;              // ReflectionsQuality of the quality drawn
			int32_t DrawnPreset = -1;       // The Scene view's latest frame's preset (-1: no frame)
			int32_t ProjectPreset = -1;
			std::string Text;

			bool Matches(const ReflectionsLine& other) const
			{
				return Asks == other.Asks && Mode == other.Mode && DrawnPreset == other.DrawnPreset && ProjectPreset == other.ProjectPreset;
			}
		};
		ReflectionsLine m_ReflectionsLine;
		// The Nav Doors that changed since the inspected surface's bake, counted again at Next or for another mesh or surface.
		struct ChangedDoors
		{
			std::weak_ptr<const NavMeshAsset> NavMesh;
			UUID Surface = UUID::Null();
			uint32_t Count = 0;
			std::chrono::steady_clock::time_point Next;
		};
		ChangedDoors m_ChangedDoors;
		MaterialEditor m_MaterialEditor;
		// The Dimensions and Anchor rows under the Transform.
		TransformDimensions m_Dimensions;
		// The model whose clips the shown Animator's first graph would be made from (null: none), looked up again when its
		// skeleton or the project's assets change.
		struct AnimatorStart
		{
			AssetHandle Skeleton = UUID::Null();
			uint64_t ChangeVersion = 0;
			AssetHandle Model = UUID::Null();
		};
		AnimatorStart m_AnimatorStart;
		// The rotation of several entities being edited, until the widget reports the edit finished.
		std::optional<RotationAnglesEdit> m_RotationEdit;
		// The drag of a field over several entities of the running scene, which has no undo step to drop: each entity's own value
		// from before it, for a cancel. Until the widget reports the edit finished.
		struct RunningDrag
		{
			std::string Component;
			std::string Property;
			std::vector<std::pair<UUID, PropertyValue>> Values;
		};
		std::optional<RunningDrag> m_RunningDrag;
		struct PendingCommand
		{
			std::string Name;
			nlohmann::json Parameters;
		};
		std::optional<PendingCommand> m_PendingPrefabCommand;
		// The Overrides menu's rows: each override's entity in the scene and label, found by walking the instance once for
		// the list they were made from, and again only when the history, the hierarchy or the instance change.
		struct OverrideRow
		{
			UUID Target = UUID::Null(); // Null: the instance removed the entity
			std::string Label;
			nlohmann::json Parameters;  // prefab.apply and prefab.revert of the override alone
		};
		struct OverrideRows
		{
			const Scene* ForScene = nullptr;
			UUID Root = UUID::Null();
			uint64_t UndoVersion = UINT64_MAX;
			uint64_t HierarchyVersion = UINT64_MAX;
			std::vector<PrefabOverride> Overrides;
			std::vector<OverrideRow> Rows;
		};
		OverrideRows m_OverrideRows;
		uint64_t m_OverrideRowsBuilds = 0;
		const std::vector<OverrideRow>& GetOverrideRows(EditorContext& context, const PrefabView& view);
	};

}
