#include "Panels/SceneHierarchyPanel.h"

#include "Editor/CommandUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/EditorWorld.h"
#include "Editor/EditorPlacement.h"
#include "Editor/GameUIPresets.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/PlanarReflectionStatus.h"
#include "Editor/PrefabSync.h"
#include "Editor/ProjectTemplates.h"
#include "Editor/SceneCursor.h"
#include "Editor/UndoStack.h"
#include "UI/BlenderActions.h"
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

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/Math/Math.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneHierarchy.h>
#include <Strata/Scene/StaticGeometry.h>
#include <Strata/World/WorldAsset.h>

#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <utility>

namespace Strata
{

	namespace
	{

		struct EntityPreset
		{
			const char* Icon;
			const char* Label;
			const char* Name;
			nlohmann::json Components;
			const char* OtherWords = ""; // What Blender and others call it, for typing in the menu
		};

		nlohmann::json MeshRenderer(AssetHandle mesh)
		{
			return { { "Mesh", UUIDToJson(mesh) } };
		}

		// Blocks (cubes and planes) draw the blockout grid, laid in meters whatever their size (BuiltinAssets::BlockoutMaterial);
		// round shapes keep the default material, whose mesh coordinates follow their curve.
		nlohmann::json BlockMeshRenderer(AssetHandle mesh)
		{
			return { { "Mesh", UUIDToJson(mesh) }, { "Material", UUIDToJson(BuiltinAssets::BlockoutMaterial) } };
		}

		// A convex hull of the entity's own mesh (MeshColliderComponent::Mesh unset: the MeshRenderer's).
		nlohmann::json ConvexMeshCollider()
		{
			return { { "Convex", true } };
		}

		// The built-in meshes (MeshFactory, as RendererRegistration makes them) with the colliders their bounds give: static
		// bodies (no RigidBody) that what moves collides with.
		std::vector<EntityPreset> GetMeshPresets()
		{
			return {
				{ Icons::Box, "Cube", "Cube", { { "MeshRenderer", BlockMeshRenderer(BuiltinAssets::CubeMesh) },
					{ "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } } }, "box block" },
				{ Icons::Globe, "Sphere", "Sphere", { { "MeshRenderer", MeshRenderer(BuiltinAssets::SphereMesh) },
					{ "SphereCollider", { { "Radius", 0.5 } } } }, "uv icosphere ball" },
				// A plane is a thin box whose top is the plane, so that what rests on it touches the visible surface.
				{ Icons::Square, "Plane", "Plane", { { "MeshRenderer", BlockMeshRenderer(BuiltinAssets::PlaneMesh) },
					{ "BoxCollider", { { "HalfExtents", { 0.5, 0.01, 0.5 } }, { "Offset", { 0.0, -0.01, 0.0 } } } } }, "grid floor" },
				{ Icons::Cylinder, "Cylinder", "Cylinder", { { "MeshRenderer", MeshRenderer(BuiltinAssets::CylinderMesh) },
					{ "MeshCollider", ConvexMeshCollider() } } },
				{ Icons::Pill, "Capsule", "Capsule", { { "MeshRenderer", MeshRenderer(BuiltinAssets::CapsuleMesh) },
					{ "CapsuleCollider", { { "Radius", 0.5 }, { "HalfHeight", 0.5 } } } } },
				{ Icons::Cone, "Cone", "Cone", { { "MeshRenderer", MeshRenderer(BuiltinAssets::ConeMesh) }, { "MeshCollider", ConvexMeshCollider() } } },
				{ Icons::Torus, "Torus", "Torus", { { "MeshRenderer", MeshRenderer(BuiltinAssets::TorusMesh) }, { "MeshCollider", ConvexMeshCollider() } } },
				// A ramp for blockouts: its convex hull is its own shape, so a character walks up the slope.
				{ Icons::TriangleRight, "Wedge", "Wedge", { { "MeshRenderer", MeshRenderer(BuiltinAssets::WedgeMesh) }, { "MeshCollider", ConvexMeshCollider() } }, "ramp slope" } };
		}

		// The same meshes without colliders (the Create menu's "Mesh only" submenu).
		std::vector<EntityPreset> GetMeshOnlyPresets()
		{
			std::vector<EntityPreset> presets = GetMeshPresets();
			for (EntityPreset& preset : presets)
				preset.Components = { { "MeshRenderer", preset.Components["MeshRenderer"] } };
			return presets;
		}

		// A sun shines from up in the sky, as a new project's does: unturned, a directional light shines level and lights no ground.
		nlohmann::json GetSunTransform()
		{
			const glm::quat rotation = Math::LookRotation(-ProjectTemplates::GetBasic3DSunDirection());
			return { { "Rotation", { rotation.x, rotation.y, rotation.z, rotation.w } } };
		}

		std::vector<EntityPreset> GetPresets()
		{
			std::vector<EntityPreset> presets = { { Icons::SquareDashed, "Empty", "Entity", nlohmann::json::object() } };
			for (EntityPreset& preset : GetMeshPresets())
				presets.push_back(std::move(preset));
			presets.insert(presets.end(), {
				{ Icons::Video, "Camera", "Camera", { { "Camera", nlohmann::json::object() } } },
				{ Icons::Sun, "Directional Light", "Directional Light", { { "DirectionalLight", nlohmann::json::object() }, { "Transform", GetSunTransform() } }, "sun lamp" },
				{ Icons::Lightbulb, "Point Light", "Point Light", { { "PointLight", nlohmann::json::object() } }, "lamp bulb" },
				{ Icons::Flashlight, "Spot Light", "Spot Light", { { "SpotLight", nlohmann::json::object() } }, "lamp torch" },
				{ Icons::LampCeiling, "Rect Light", "Rect Light", { { "RectLight", nlohmann::json::object() } }, "area lamp" },
				{ Icons::CloudSun, "Sky Light", "Sky Light", { { "SkyLight", { { "Source", "Atmosphere" } } } }, "world ambient environment" },
				{ Icons::Aperture, "Post Process", "Post Process", { { "PostProcess", nlohmann::json::object() } }, "exposure bloom color grading" },
				{ Icons::Sticker, "Decal", "Decal", { { "Decal", nlohmann::json::object() } } },
				{ Icons::Type, "3D Text", "Text", { { "Text", nlohmann::json::object() } } },
				{ Icons::Volume2, "Audio Source", "Audio Source", { { "AudioSource", nlohmann::json::object() } }, "speaker sound" } });
			return presets;
		}

		// The surface a new top-level entity goes on: `at` (under the mouse), else the 3D cursor while it shows (as Blender adds
		// at its cursor, aligned to the world: the cursor's rotation, which Shift+right click never sets, is no surface's), else
		// the surface under the view's pivot.
		EditorPlacement::Surface FindCreateSurface(EditorContext& context, const std::optional<EditorPlacement::Surface>& at)
		{
			const SceneCursor& cursor = context.GetSceneCursor();
			if (at)
				return *at;
			if (cursor.Visible)
				return { cursor.Position, glm::vec3(0.0f, 1.0f, 0.0f), true };
			return EditorPlacement::FindPivotSurface(*context.GetActiveScene(), context.GetViewport().GetCamera());
		}

		// Where a new top-level entity of a preset goes on its surface (FindCreateSurface): resting on it, its mesh's bounds
		// touching it.
		glm::vec3 PlacePreset(const EntityPreset& preset, const EditorPlacement::Surface& surface)
		{
			AABB bounds;
			const nlohmann::json* renderer = JsonUtils::Find(preset.Components, "MeshRenderer");
			const nlohmann::json* mesh = renderer ? JsonUtils::Find(*renderer, "Mesh") : nullptr;
			if (const std::optional<UUID> handle = mesh ? UUIDFromJson(*mesh) : std::nullopt)
				bounds = EditorPlacement::GetMeshBounds(*handle);
			return EditorPlacement::RestOn(surface, bounds);
		}

		// Creates an entity of a preset (entity.create) and selects it: under the parent at its origin, or at the top level
		// where the view looks (PlacePreset).
		void CreatePreset(EditorContext& context, const EditorCommandRegistry& commands, const EntityPreset& preset, UUID parent,
			const std::optional<EditorPlacement::Surface>& at = std::nullopt)
		{
			nlohmann::json parameters = { { "name", preset.Name }, { "components", preset.Components } };
			if (parent.IsValid())
			{
				parameters["parent"] = UUIDToJson(parent);
			}
			else if (JsonUtils::Find(preset.Components, "Decal"))
			{
				// A decal lies on the surface: its box centered there, its +Y along the surface's normal, so it projects onto it
				// (turned the other way it would show nothing).
				const EditorPlacement::Surface surface = FindCreateSurface(context, at);
				const glm::vec3 normal = glm::length(surface.Normal) > 1e-6f ? glm::normalize(surface.Normal) : glm::vec3(0.0f, 1.0f, 0.0f);
				const glm::quat rotation(glm::vec3(0.0f, 1.0f, 0.0f), normal); // The shortest turn from +Y (glm handles a normal along -Y)
				parameters["components"]["Transform"] = { { "Translation", { surface.Point.x, surface.Point.y, surface.Point.z } },
					{ "Rotation", { rotation.x, rotation.y, rotation.z, rotation.w } } };
			}
			else
			{
				const glm::vec3 translation = PlacePreset(preset, FindCreateSurface(context, at));
				parameters["components"]["Transform"]["Translation"] = { translation.x, translation.y, translation.z };
			}
			const nlohmann::json created = RunEditorCommand(context, commands, "entity.create", parameters);
			if (created.is_object())
			{
				if (const std::optional<UUID> id = UUIDFromJson(created["id"]))
					context.Select(*id);
			}
		}

		// The last light of the Create menu, after which Room Probe goes.
		constexpr std::string_view c_LastLightPreset = "Sky Light";
		// How far off the surface it is made on a Room Probe starts (a meter above the floor): Fit to Room then centers it.
		constexpr float c_RoomProbeOffset = 1.0f;

		// A Room Probe (lighting.addRoomProbe) where a preset would go (PlacePreset's surface), a meter off it into the room.
		void CreateRoomProbe(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner,
			const std::optional<EditorPlacement::Surface>& at)
		{
			const EditorPlacement::Surface surface = FindCreateSurface(context, at);
			const glm::vec3 position = surface.Point + surface.Normal * c_RoomProbeOffset;
			// Made and fitted at once, then selected (as every Create item), so its box and its bake's progress show while it bakes.
			const nlohmann::json created = RunEditorCommand(context, commands, "lighting.addRoomProbe",
				{ { "position", { position.x, position.y, position.z } }, { "bake", false } });
			if (!created.is_object())
				return;
			const std::optional<UUID> id = UUIDFromJson(created["entity"]);
			if (!id)
				return;
			context.Select(*id);
			RunEditorCommandDeferred(runner, context, commands, "lighting.bakeProbes", { { "entities", { created["entity"] } }, { "untilSettled", true } });
		}

		// A Planar Reflection on a flat face and as large as it (lighting.addPlanarReflection, which takes frames while the mesh loads), then
		// selected: on the parent's mesh, else on the surface the menu was opened over, else on the selected mesh (its largest face turned
		// toward the camera), else on the surface a preset would rest on. A parent without a mesh gets one of the default size.
		void CreatePlanarReflection(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, UUID parent,
			const std::optional<EditorPlacement::Surface>& at)
		{
			const auto toJson = [](const glm::vec3& value) { return nlohmann::json { value.x, value.y, value.z }; };
			Scene& scene = *context.GetActiveScene();
			nlohmann::json parameters = nlohmann::json::object();
			const Entity under = parent.IsValid() ? scene.GetEntityByUUID(parent) : Entity();
			if (parent.IsValid() && !PlanarReflectionFit::IsSurface(scene, under))
			{
				CreatePreset(context, commands, EntityPreset { Icons::MirrorRectangular, "Planar Reflection", "Planar Reflection",
					{ { "PlanarReflection", nlohmann::json::object() } } }, parent);
				return;
			}
			const std::optional<PlanarReflectionFit::NearSurface> pointed = at && at->Hit
				? PlanarReflectionFit::FindSurface(scene, at->Point, at->Normal, glm::vec3(0.0f), glm::vec3(0.0f)) : std::nullopt;
			const Entity selected = context.GetPrimarySelection();
			if (under || (!pointed && PlanarReflectionFit::IsSurface(scene, selected)))
			{
				parameters["surface"] = UUIDToJson((under ? under : selected).GetUUID());
				parameters["viewer"] = toJson(context.GetViewport().GetCamera().GetPosition());
			}
			else if (pointed)
			{
				parameters["surface"] = UUIDToJson(pointed->Surface.GetUUID());
				parameters["point"] = toJson(pointed->Point);
				parameters["direction"] = toJson(pointed->Normal);
			}
			else
			{
				// Over nothing (the sky) `at` is a place in the air.
				const EditorPlacement::Surface place = FindCreateSurface(context, at && at->Hit ? at : std::nullopt);
				parameters["point"] = toJson(place.Point);
				parameters["direction"] = toJson(place.Normal);
			}
			runner.Run(context, commands, "lighting.addPlanarReflection", parameters, [&context](const EditorCommandResult& result)
			{
				if (!result.Success)
				{
					if (result.ErrorKind != EditorCommandError::Cancelled)
						ST_ERROR("lighting.addPlanarReflection: {}", result.Error);
					return;
				}
				const std::optional<UUID> id = UUIDFromJson(result.Value["entity"]);
				if (!id)
					return;
				context.Select(*id);
				if (result.Value["existing"] == nlohmann::json(true))
				{
					const Entity existing = context.GetActiveScene()->GetEntityByUUID(*id);
					EditorNotification notification;
					notification.Title = "Already a Planar Reflection";
					notification.Message = fmt::format("'{}' lies on this surface: it is selected now", existing ? existing.GetName() : std::string("Planar Reflection"));
					context.GetNotifications().Post(std::move(notification));
				}
			}, CommandOrigin { CommandSource::UI });
		}

		// How far above the surface under it a new lake lies, as lighting.addWater lays one on its parent: a puddle's depth, so that the ground
		// does not show through in patches.
		constexpr float c_WaterDepth = 0.05f;

		// A rippling lake with its own mirror (lighting.addWater), selected once it is there: on the parent's top (at its origin
		// where it draws nothing), or level at the place a preset would rest on.
		void CreateWater(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, UUID parent,
			const std::optional<EditorPlacement::Surface>& at)
		{
			nlohmann::json parameters = nlohmann::json::object();
			if (parent.IsValid())
			{
				parameters["parent"] = UUIDToJson(parent);
			}
			else
			{
				const EditorPlacement::Surface surface = FindCreateSurface(context, at);
				parameters["translation"] = { surface.Point.x, surface.Point.y + (surface.Hit ? c_WaterDepth : 0.0f), surface.Point.z };
			}
			runner.Run(context, commands, "lighting.addWater", parameters, [&context](const EditorCommandResult& result)
			{
				if (!result.Success)
				{
					if (result.ErrorKind != EditorCommandError::Cancelled)
						ST_ERROR("lighting.addWater: {}", result.Error);
					return;
				}
				if (const std::optional<UUID> id = UUIDFromJson(result.Value["entity"]))
					context.Select(*id);
			}, CommandOrigin { CommandSource::UI });
		}

		// A mirror to hang on a wall (lighting.addMirror), selected once it is there: flat on the wall under the mouse; on a floor,
		// or over nothing, it stands there and looks at the camera.
		void CreateMirror(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, const std::optional<EditorPlacement::Surface>& at)
		{
			constexpr float c_FloorSlope = 0.7f;      // A surface that looks up more than this is a floor
			constexpr float c_StandingHeight = 0.8f;  // The middle of the command's 1.6 m
			const EditorPlacement::Surface surface = FindCreateSurface(context, at);
			glm::vec3 point = surface.Point;
			glm::vec3 direction = surface.Normal;
			if (!surface.Hit || direction.y > c_FloorSlope)
			{
				point.y += c_StandingHeight;
				const glm::vec3 toCamera = context.GetViewport().GetCamera().GetPosition() - point;
				direction = glm::length(glm::vec2(toCamera.x, toCamera.z)) > 1.0e-3f ? glm::vec3(toCamera.x, 0.0f, toCamera.z) : glm::vec3(0.0f, 0.0f, 1.0f);
			}
			runner.Run(context, commands, "lighting.addMirror", { { "point", { point.x, point.y, point.z } }, { "direction", { direction.x, direction.y, direction.z } } },
				[&context](const EditorCommandResult& result)
			{
				if (!result.Success)
				{
					if (result.ErrorKind != EditorCommandError::Cancelled)
						ST_ERROR("lighting.addMirror: {}", result.Error);
					return;
				}
				if (const std::optional<UUID> id = UUIDFromJson(result.Value["entity"]))
					context.Select(*id);
				// One mirror more than a view draws looks broken, and which one it is changes as the camera moves.
				const ViewportRenderer* renderer = PlanarReflectionStatus::FindShownRenderer(context);
				const std::string tooMany = PlanarReflectionStatus::DescribeTooMany(*context.GetEditScene(), renderer ? renderer->GetStats().Quality : context.GetGameQuality());
				if (tooMany.empty())
					return;
				EditorNotification notification;
				notification.Title = "Not every mirror is drawn at once";
				notification.Message = tooMany;
				notification.SettingsPage = RendererQuality::c_SectionId;
				notification.SettingsField = "PlanarReflections";
				notification.Group = "TooManyMirrors";
				context.GetNotifications().Post(std::move(notification));
			}, CommandOrigin { CommandSource::UI });
		}

		// The particle effect presets of the Effects submenu (vfx.addPreset), with their icons.
		struct EffectPreset
		{
			const char* Icon;
			const char* Name; // ParticleSystemEdit's preset
			const char* Description;
			bool Textured; // Draws flipbooks of the editor's presets, which the first placement copies into the project
		};
		constexpr EffectPreset c_EffectPresets[] = {
			{ Icons::Flame, "Fire", "A small fire of a few open flames, with embers, smoke and a warm light: a brazier, a torch, anything seen in the dark", true },
			{ Icons::Flame, "Campfire", "The flames of a log fire, a meter wide (lay your own logs or stones at its foot): dense enough to hold in full daylight, with embers, "
				"smoke and a warm light", true },
			{ Icons::CloudFog, "Smoke", "A rising column of smoke", true },
			{ Icons::Sparkles, "Sparks", "Sparks in bursts that bounce on the surface they start from", true },
			{ Icons::Wind, "Dust", "Dust stirred up near the ground", true },
			{ Icons::Sparkle, "Empty", "One plain emitter to start from", false } };

		// A menu row's tooltip: its description, wrapped at a width relative to the font, where its textures go and how the presets
		// share effects.
		void DrawEffectPresetTooltip(const EffectPreset& preset)
		{
			if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) || !UI::BeginTooltip())
				return;
			ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
			ImGui::TextUnformatted(preset.Description);
			if (preset.Textured)
				ImGui::TextColored(UI::GetThemeColors().TextSecondary, "%s", "The first one copies its textures into Effects/Flipbooks.");
			ImGui::TextColored(UI::GetThemeColors().TextSecondary, "%s",
				"Effects you place from one preset share an effect until you change it; after that a new copy is made.");
			ImGui::PopTextWrapPos();
			UI::EndTooltip();
		}

		// An entity playing a preset's effect (vfx.addPreset, which reuses the project's asset of the preset while it is unchanged
		// and else makes a fresh one, taking frames), selected once it is there: under the parent at its origin, or at the top level with
		// its origin on the surface a preset would rest on (an effect plays around its origin).
		void CreateEffect(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, std::string_view preset, UUID parent,
			const std::optional<EditorPlacement::Surface>& at)
		{
			nlohmann::json parameters = { { "preset", preset } };
			if (parent.IsValid())
				parameters["parent"] = UUIDToJson(parent);
			else
			{
				const glm::vec3 translation = PlacePreset(EntityPreset { Icons::Sparkle, "Effect", "Effect", nlohmann::json::object() }, FindCreateSurface(context, at));
				parameters["translation"] = { translation.x, translation.y, translation.z };
			}
			runner.Run(context, commands, "vfx.addPreset", parameters, [&context](const EditorCommandResult& result)
			{
				if (!result.Success)
				{
					if (result.ErrorKind != EditorCommandError::Cancelled)
						ST_ERROR("vfx.addPreset: {}", result.Error);
					return;
				}
				if (const std::optional<UUID> id = UUIDFromJson(result.Value["id"]))
					context.Select(*id);
			}, CommandOrigin { CommandSource::UI });
		}

		// How far a new navigation surface's bounds reach beyond the static geometry: room for agents at its edges.
		constexpr float c_NavSurfaceMargin = 1.0f;

		// A NavMesh Surface whose bounds (Use Bounds on) hold the scene's static geometry, centered on it, with the agent of the
		// scene's widest and tallest character controllers (so that the first bake warns about none of them), then selected;
		// where a preset would go, with the bounds off, in a scene without static colliders. A scene has one surface: when it
		// has one already, that one is selected instead.
		void CreateNavMeshSurface(EditorContext& context, const EditorCommandRegistry& commands, const std::optional<EditorPlacement::Surface>& at)
		{
			Scene& scene = *context.GetActiveScene();
			if (const Entity existing = FindNavMeshSurface(scene))
			{
				context.Select(existing.GetUUID());
				return;
			}
			std::vector<StaticGeometryShape> shapes;
			std::vector<AssetHandle> pending;
			StaticGeometryRegistry::Gather(scene, AABB(), shapes, pending);
			AABB bounds;
			for (const StaticGeometryShape& shape : shapes)
				bounds.Expand(shape.Bounds);
			nlohmann::json surface = nlohmann::json::object();
			glm::vec3 position = FindCreateSurface(context, at).Point;
			// Meshes of colliders still loading have no bounds yet: a box without them would leave them out of every bake.
			if (bounds.IsValid() && pending.empty())
			{
				const glm::vec3 size = bounds.GetSize() + glm::vec3(2.0f * c_NavSurfaceMargin);
				position = bounds.GetCenter();
				surface = { { "UseBounds", true }, { "BoundsSize", { size.x, size.y, size.z } } };
			}
			float radius = 0.0f;
			float height = 0.0f;
			float climb = 0.0f;
			float slope = 0.0f;
			for (const auto [handle, controller] : scene.GetRegistry().view<CharacterControllerComponent>().each())
			{
				if (!scene.IsActiveInHierarchy(Entity(handle, &scene)))
					continue;
				radius = std::max(radius, controller.Radius);
				height = std::max(height, controller.Height);
				climb = std::max(climb, controller.StepHeight);
				slope = std::max(slope, controller.MaxSlopeDegrees);
			}
			if (radius > 0.0f)
			{
				surface["AgentRadius"] = std::max(radius, 0.05f);
				surface["AgentHeight"] = height;
				surface["MaxClimb"] = climb;
				surface["MaxSlope"] = std::clamp(slope, 0.0f, 89.0f);
			}
			const nlohmann::json parameters = { { "name", "Navigation Surface" }, { "components", { { "NavMeshSurface", surface },
				{ "Transform", { { "Translation", { position.x, position.y, position.z } } } } } } };
			const nlohmann::json created = RunEditorCommand(context, commands, "entity.create", parameters);
			if (created.is_object())
			{
				if (const std::optional<UUID> id = UUIDFromJson(created["id"]))
					context.Select(*id);
			}
		}

		// A character that walks the baked surface, standing where the menu was opened (the placement surface's point): a
		// Character Controller with a NavAgent of its size (Movement Auto walks the controller), and a capsule child to see it
		// by, in one undo step.
		void CreateNavAgent(EditorContext& context, const EditorCommandRegistry& commands, const std::optional<EditorPlacement::Surface>& at)
		{
			const glm::vec3 position = FindCreateSurface(context, at).Point;
			const CharacterControllerComponent controller;
			const nlohmann::json parameters = { { "name", "Agent" }, { "components", {
				{ "Transform", { { "Translation", { position.x, position.y, position.z } } } },
				{ "CharacterController", nlohmann::json::object() },
				{ "NavAgent", { { "Radius", controller.Radius }, { "Height", controller.Height } } } } } };
			UndoStack& undo = context.GetUndoStack();
			const bool grouped = undo.BeginGroup("Create Agent");
			const nlohmann::json created = RunEditorCommand(context, commands, "entity.create", parameters);
			const std::optional<UUID> id = created.is_object() ? UUIDFromJson(created["id"]) : std::nullopt;
			if (id)
			{
				// The built-in capsule (2 m tall, 0.5 m radius, centered) scaled to the controller, whose base is the entity's origin.
				const float radiusScale = controller.Radius / 0.5f;
				const float heightScale = controller.Height / 2.0f;
				const nlohmann::json body = { { "name", "Body" }, { "parent", UUIDToJson(*id) }, { "components", {
					{ "Transform", { { "Translation", { 0.0f, controller.Height * 0.5f, 0.0f } }, { "Scale", { radiusScale, heightScale, radiusScale } } } },
					{ "MeshRenderer", MeshRenderer(BuiltinAssets::CapsuleMesh) } } } };
				RunEditorCommand(context, commands, "entity.create", body);
			}
			if (grouped)
				undo.EndGroup();
			if (id)
				context.Select(*id);
		}

		// The game UI's presets (ui.create): under the parent, or under a new canvas when the parent is outside every canvas.
		const char* GetUIPresetIcon(UIPresetType type)
		{
			switch (type)
			{
				case UIPresetType::Canvas: return Icons::AppWindow;
				case UIPresetType::Panel: return Icons::PanelTop;
				case UIPresetType::Image: return Icons::Image;
				case UIPresetType::Text: return Icons::Type;
				case UIPresetType::Button: return Icons::RectangleHorizontal;
				case UIPresetType::Toggle: return Icons::ToggleRight;
				case UIPresetType::Slider: return Icons::SlidersHorizontal;
				case UIPresetType::InputField: return Icons::TextCursorInput;
				case UIPresetType::HorizontalLayout: return Icons::Columns3;
				case UIPresetType::VerticalLayout: return Icons::Rows3;
				case UIPresetType::GridLayout: return Icons::LayoutGrid;
			}
			return Icons::Image;
		}

		void CreateUIPreset(EditorContext& context, const EditorCommandRegistry& commands, UIPresetType type, UUID parent)
		{
			nlohmann::json parameters = { { "type", GameUIPresets::GetTypeName(type) } };
			if (parent.IsValid())
				parameters["parent"] = UUIDToJson(parent);
			const nlohmann::json created = RunEditorCommand(context, commands, "ui.create", parameters);
			if (created.is_object())
			{
				if (const std::optional<UUID> id = UUIDFromJson(created["entity"]))
					context.Select(*id);
			}
		}

		const EntityPreset* FindPreset(const std::vector<EntityPreset>& presets, std::string_view label)
		{
			for (const EntityPreset& preset : presets)
			{
				if (label == preset.Label)
					return &preset;
			}
			return nullptr;
		}

		const ImVec4& GetPlayStateColor(const EditorContext& context)
		{
			const UI::ThemeColors::PlayStateColors& colors = UI::GetThemeColors().PlayState;
			if (context.IsPaused())
				return colors.Paused;
			return context.GetSceneState() == SceneState::Simulate ? colors.Simulate : colors.Play;
		}

		nlohmann::json ToJson(const std::vector<UUID>& ids)
		{
			nlohmann::json array = nlohmann::json::array();
			for (const UUID id : ids)
				array.push_back(UUIDToJson(id));
			return array;
		}

		// Whether the entity is the root of a prefab instance: it comes from a prefab, its parent does not (from that one).
		bool IsPrefabRoot(const entt::registry& registry, entt::entity entity)
		{
			const PrefabInstanceComponent* prefab = registry.try_get<PrefabInstanceComponent>(entity);
			if (!prefab)
				return false;
			const entt::entity parent = registry.get<HierarchyComponent>(entity).Parent;
			const PrefabInstanceComponent* parentPrefab = parent != entt::null ? registry.try_get<PrefabInstanceComponent>(parent) : nullptr;
			return !parentPrefab || parentPrefab->Prefab != prefab->Prefab;
		}

		std::string GetAssetName(AssetHandle handle)
		{
			if (AssetManager::HasActive())
			{
				if (const std::optional<AssetMetadata> metadata = AssetManager::GetActive()->GetMetadata(handle))
					return metadata->Name.empty() ? metadata->Path : metadata->Name;
			}
			return handle.ToString();
		}

		// A row's selection data in the multi-select scope: its entity's handle, which (unlike its row index) still names the
		// same entity when rows appear or disappear above it between the two clicks of a range. Never
		// ImGuiSelectionUserData_Invalid (-1): handles are unsigned 32-bit.
		ImGuiSelectionUserData ToSelectionData(entt::entity handle)
		{
			return static_cast<ImGuiSelectionUserData>(entt::to_integral(handle));
		}

		// A small icon button on a row (the eye, the prefab badge) without a probe key: rows come and go, the probe keeps a
		// fixed set of keys. Returns true when clicked.
		bool RowButton(const char* id, const char* icon, const ImVec4& color, const ImVec2& position, float size, const char* tooltip)
		{
			ImGui::SetCursorScreenPos(position);
			const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
			const bool hovered = ImGui::IsItemHovered();
			const ImVec2 iconSize = ImGui::CalcTextSize(icon);
			ImGui::GetWindowDrawList()->AddText(ImVec2(position.x + (size - iconSize.x) * 0.5f, position.y + (size - iconSize.y) * 0.5f),
				ImGui::GetColorU32(hovered ? UI::GetThemeColors().Text : color), icon);
			if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip(tooltip);
			return pressed;
		}

		// The Create menu's items: a menu with submenus, or the items a filter's text matches, in one list with the submenu each is
		// from. One creation menu is open at a time: its items are recorded as "Create.<Preset>", a submenu's as
		// "Create.<Submenu>.<Item>".
		class CreateMenuItems
		{
		public:
			explicit CreateMenuItems(UI::MenuFilter* filter)
				: m_Filter(filter && filter->IsFiltering() ? filter : nullptr)
			{
			}

			// `otherWords`: what else the filter finds it by. `tooltip`: null for none.
			bool Item(const char* icon, std::string_view label, std::string_view otherWords = {}, const char* tooltip = nullptr, bool enabled = true)
			{
				bool chosen = false;
				if (m_Filter)
				{
					chosen = m_Filter->Item(icon, label, m_Group, otherWords, enabled);
					if (!m_Filter->WasDrawn())
						return false;
				}
				else
				{
					chosen = ImGui::MenuItem(fmt::format("{}  {}", icon, label).c_str(), nullptr, false, enabled);
				}
				UI::ItemProbe::Record(fmt::format("Create.{}{}", m_Probe, label), enabled);
				if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
					UI::Tooltip(tooltip);
				return chosen;
			}

			// A submenu, recorded as "Create.<probe>"; EndGroup follows only when it answered true. A filter's list has no
			// submenus: it takes the items in them. `tooltip`: null for none.
			bool BeginGroup(const char* icon, const char* label, const char* probe, bool enabled = true, const char* tooltip = nullptr)
			{
				if (m_Filter && !enabled)
					return false;
				if (!m_Filter)
				{
					const bool open = ImGui::BeginMenu(fmt::format("{}  {}", icon, label).c_str(), enabled);
					UI::ItemProbe::Record(fmt::format("Create.{}", probe), enabled);
					if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
						UI::Tooltip(tooltip);
					if (!open)
						return false;
				}
				m_Group = label;
				m_Probe = fmt::format("{}.", probe);
				return true;
			}

			// Whether the item just asked for is shown, for what the caller adds to it.
			bool WasDrawn() const { return !m_Filter || m_Filter->WasDrawn(); }

			void EndGroup()
			{
				if (!m_Filter)
					ImGui::EndMenu();
				m_Group = "";
				m_Probe.clear();
			}
		private:
			UI::MenuFilter* m_Filter;
			const char* m_Group = "";
			std::string m_Probe;
		};

		void DrawCreateItems(CreateMenuItems& items, EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, UUID parent,
			const SceneHierarchyPanel::MenuSchedule& schedule, const std::optional<EditorPlacement::Surface>& at)
		{
			auto run = [&schedule](std::function<void()> action)
			{
				if (schedule)
					schedule(std::move(action));
				else
					action();
			};
			auto drawPreset = [&](const EntityPreset& preset)
			{
				if (items.Item(preset.Icon, preset.Label, preset.OtherWords))
					run([&context, &commands, preset, parent, at]() { CreatePreset(context, commands, preset, parent, at); });
			};
			const std::vector<EntityPreset> meshes = GetMeshPresets();
			for (const EntityPreset& preset : GetPresets())
			{
				drawPreset(preset);
				// A Room Probe follows the lights: a reflection probe fitted to the room and baked until settled, which takes frames.
				if (std::string_view(preset.Label) == c_LastLightPreset && !parent.IsValid())
				{
					const char* tooltip = context.IsPlaying() ? "Stop playing to add a Room Probe: it bakes the edited scene"
						: "A reflection probe that lights the room it stands in: fitted to the walls, floor and ceiling, then baked until "
						  "its light settles. It is a Room: outdoor haze and fog stay outside";
					if (items.Item(Icons::ScanBox, "Room Probe", "reflection probe indoor light", tooltip, !context.IsPlaying()))
						run([&context, &commands, &runner, at]() { CreateRoomProbe(context, commands, runner, at); });
				}
				if (std::string_view(preset.Label) == c_LastLightPreset && !parent.IsValid())
				{
					const char* tooltip = context.IsPlaying() ? "Stop playing to add a mirror: its reflection is fitted to the edited scene"
						: "A mirror of 1 x 1.6 m on the wall under the mouse, standing up on a floor. Scale it to any size. A view shows two of them at once at High "
						  "and Ultra, one at Low and Medium (Graphics Quality). To make a floor or a wall that is there already reflect, use Planar Reflection";
					if (items.Item(Icons::MirrorRectangular, "Mirror", "looking glass wall reflection", tooltip, !context.IsPlaying()))
						run([&context, &commands, &runner, at]() { CreateMirror(context, commands, runner, at); });
				}
				if (std::string_view(preset.Label) == c_LastLightPreset)
				{
					const char* tooltip = context.IsPlaying() ? "Stop playing to add a Planar Reflection: it is fitted to the edited scene"
						: "A true mirror image on a flat, smooth surface that is there already: a polished floor, a table top. It is laid on the surface under the "
						  "mouse, else on the selected mesh, as large as the flat face, and moves with it";
					if (items.Item(Icons::MirrorRectangular, "Planar Reflection", "mirror water lake wet floor glass", tooltip, !context.IsPlaying()))
						run([&context, &commands, &runner, parent, at]() { CreatePlanarReflection(context, commands, runner, parent, at); });
				}
				// The plain meshes follow the ones with colliders.
				if (std::string_view(preset.Label) != meshes.back().Label)
					continue;
				if (items.BeginGroup(Icons::Shapes, "Mesh only", "MeshOnly", true, "The same meshes without colliders"))
				{
					for (const EntityPreset& plain : GetMeshOnlyPresets())
						drawPreset(plain);
					items.EndGroup();
				}
				const bool canAddWater = context.HasProject() && !context.IsPlaying();
				const char* water = !context.HasProject() ? "Open a project to add water: its material is an asset of the project"
					: context.IsPlaying() ? "Stop playing to add water: its reflection is fitted to the edited scene"
					: "A lake of 20 x 20 m with ripples and a true mirror image. Scale it to any size; Ripples, at the end of its material, "
					  "says how windy it is. The ripples move once the game plays; from below the water does not show";
				if (items.Item(Icons::Waves, "Water", "lake pond pool puddle river sea ocean ripples", water, canAddWater))
					run([&context, &commands, &runner, parent, at]() { CreateWater(context, commands, runner, parent, at); });
			}

			// Particle effects from the presets: Fire, Campfire, Smoke, Sparks, Dust and an empty one to start from. The header says only why
			// it is off: over an open menu a tooltip would cover the rows it describes (each row has its own).
			if (items.BeginGroup(Icons::Flame, "Effects", "Effects", context.HasProject(),
				context.HasProject() ? nullptr : "Open a project to add particle effects: they are assets of the project"))
			{
				for (const EffectPreset& preset : c_EffectPresets)
				{
					const bool chosen = items.Item(preset.Icon, preset.Name, "particles vfx");
					if (items.WasDrawn())
						DrawEffectPresetTooltip(preset);
					if (chosen)
						run([&context, &commands, &runner, name = std::string(preset.Name), parent, at]() { CreateEffect(context, commands, runner, name, parent, at); });
				}
				items.EndGroup();
			}

			// Navigation: where agents walk, sized to the scene's static geometry.
			if (!parent.IsValid() && items.BeginGroup(Icons::Footprints, "Navigation", "Navigation"))
			{
				if (items.Item(Icons::Map, "Surface", "navmesh mesh walk",
					"A NavMesh Surface around the scene's static colliders, for agents the size of its characters: bake it "
					"(its Bake button) to make the walkable surface agents find paths on. A scene has one: when it has one, it is selected"))
					run([&context, &commands, at]() { CreateNavMeshSurface(context, commands, at); });
				if (items.Item(Icons::PersonStanding, "Agent", "character enemy walk",
					"A capsule character where you point (a Character Controller with a NavAgent): it walks the baked surface "
					"to where its scripts send it, or after its Target"))
					run([&context, &commands, at]() { CreateNavAgent(context, commands, at); });
				items.EndGroup();
			}

			// The game UI's elements, made ready to use (a button with its label, a slider with its parts).
			if (items.BeginGroup(Icons::AppWindow, "UI", "UI"))
			{
				for (uint32_t index = 0; index < c_UIPresetTypeCount; index++)
				{
					const UIPresetType type = static_cast<UIPresetType>(index);
					if (items.Item(GetUIPresetIcon(type), GameUIPresets::GetDisplayName(type), "menu hud widget"))
						run([&context, &commands, type, parent]() { CreateUIPreset(context, commands, type, parent); });
				}
				items.EndGroup();
			}
		}

	}

	void SceneHierarchyPanel::DrawCreateMenu(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, UUID parent,
		const MenuSchedule& schedule, const std::optional<EditorPlacement::Surface>& at, UI::MenuFilter* filter)
	{
		CreateMenuItems items(filter);
		if (filter && filter->IsFiltering())
		{
			for (int pass = 0; pass < UI::MenuFilter::c_PassCount; pass++)
			{
				filter->BeginPass(pass);
				DrawCreateItems(items, context, commands, runner, parent, schedule, at);
			}
			return;
		}
		DrawCreateItems(items, context, commands, runner, parent, schedule, at);
	}

	void SceneHierarchyPanel::BeginRename(UUID entity)
	{
		m_Rename = RenameState();
		m_Rename.Entity = entity;
		m_Rename.Focus = true;
	}

	std::optional<SceneHierarchyPanel::RowRect> SceneHierarchyPanel::FindRowRect(UUID entity) const
	{
		for (const VisibleRow& row : m_VisibleRows)
		{
			if (row.Entity == entity)
				return row.Rect;
		}
		return std::nullopt;
	}

	SceneHierarchyPanel::PrefabBadge SceneHierarchyPanel::FindPrefabBadge(UUID entity) const
	{
		for (const VisibleRow& row : m_VisibleRows)
		{
			if (row.Entity == entity)
				return row.Badge;
		}
		return PrefabBadge::None;
	}

	void SceneHierarchyPanel::OnHidden(EditorPanelContext&)
	{
		m_Rename = RenameState();
		m_Dragged.clear();
		m_VisibleRows.clear();
	}

	void SceneHierarchyPanel::OnImGuiRender(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		m_Shell = panelContext.Shell;
		m_Deferred.clear();
		m_VisibleRows.clear();
		Scene& scene = *context.GetActiveScene();
		// Rows are rebuilt only when the hierarchy, the expansion or the filter changed.
		UpdateCellResolver(context);
		m_View.Update(context.GetActiveScene());
		UpdateReveal(context);

		if (context.IsPlaying())
		{
			const bool paused = context.IsPaused();
			UI::Banner("Hierarchy.PlayBanner", paused ? Icons::Pause : Icons::Play,
				GetPlayBannerText(context), GetPlayStateColor(context));
			ImGui::Spacing();
		}
		// While a scene is being opened, the scene shown cannot change: its rows show, disabled.
		const bool readOnly = DrawSceneLoadBanner("Hierarchy.SceneLoadBanner", context);
		ImGui::BeginDisabled(readOnly);
		DrawPrefabBreadcrumb(context, panelContext.Runner, commands);
		DrawWorldStrip(context, commands);
		DrawHeader(context, commands, panelContext.Runner);

		// While the panel (or its list) has the keyboard focus. Select All's key is the Scene view's, but Select All run from the
		// action search (F3) with only the Hierarchy shown is this panel's to run.
		if (!readOnly)
			EditorActions::HandleSelectionShortcuts(context, commands, KeymapInput::GetTriggered() == KeymapActions::c_SelectAll);
		if (!readOnly && context.AcceptsEditShortcuts() && !ImGui::GetTopMostPopupModal() && KeymapInput::IsPressed(KeymapActions::c_Rename, KeymapInput::Route::Focused))
		{
			if (const Entity primary = context.GetPrimarySelection())
				BeginRename(primary.GetUUID());
		}

		if (m_View.GetRows().empty() && !m_View.IsFiltering())
			DrawEmptyScene(context, commands, panelContext.Runner);
		else
			DrawRows(context, commands, panelContext.Runner, scene);
		ImGui::EndDisabled();

		// Applied after drawing, so the rows are never changed while they are drawn.
		std::vector<std::function<void()>> deferred = std::move(m_Deferred);
		m_Deferred.clear();
		for (const std::function<void()>& action : deferred)
			action();
	}

	void SceneHierarchyPanel::UpdateReveal(EditorContext& context)
	{
		const Ref<Scene>& scene = context.GetActiveScene();
		// A rename ends with its entity.
		if (m_Rename.Entity.IsValid() && !scene->GetEntityByUUID(m_Rename.Entity))
			m_Rename = RenameState();

		// An entity selected elsewhere (a viewport pick, a tool) is revealed; the panel's own clicks are in view already.
		const Entity primary = context.GetPrimarySelection();
		const UUID primaryId = primary ? primary.GetUUID() : UUID::Null();
		if (primaryId != m_LastPrimary)
		{
			if (primaryId.IsValid() && !m_SelectionFromPanel)
			{
				if (const HierarchyView::RevealResult reveal = m_View.Reveal(scene, primaryId); reveal.Row)
					m_ScrollToRow = reveal.Row;
			}
			m_LastPrimary = primaryId;
		}
		m_SelectionFromPanel = false;

		if (m_Rename.Entity.IsValid() && m_Rename.Focus)
		{
			if (const HierarchyView::RevealResult reveal = m_View.Reveal(scene, m_Rename.Entity); reveal.Row)
				m_ScrollToRow = reveal.Row;
		}
	}

	void SceneHierarchyPanel::UpdateCellResolver(EditorContext& context)
	{
		if (!m_CellResolverSet)
		{
			// The context outlives its panels.
			m_View.SetCellResolver([&context](AssetHandle cellScene) -> std::optional<HierarchyCell>
			{
				const EditorWorld* world = context.GetWorld();
				const std::optional<WorldCellKey> key = world ? world->FindCellKey(cellScene) : std::nullopt;
				if (!key)
					return std::nullopt;
				const Ref<WorldAsset> asset = world->GetWorldAsset();
				const WorldLayer* layer = asset ? asset->GetData().FindLayer(key->Layer) : nullptr;
				return HierarchyCell { layer ? layer->Name : std::to_string(key->Layer), key->X, key->Z };
			});
			m_CellResolverSet = true;
		}
		// Two pointer comparisons per frame: another world, or its World asset reloaded (renamed layers).
		const EditorWorld* world = context.GetWorld();
		const void* asset = world ? static_cast<const void*>(world->GetWorldAsset().get()) : nullptr;
		if (world != m_ResolvedWorld || asset != m_ResolvedWorldAsset)
		{
			m_ResolvedWorld = world;
			m_ResolvedWorldAsset = asset;
			m_View.InvalidateCells();
		}
	}

	void SceneHierarchyPanel::DrawPrefabBreadcrumb(EditorContext& context, EditorCommandRunner& runner, const EditorCommandRegistry& commands)
	{
		if (!context.IsEditingPrefab() || context.IsPlaying())
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const Ref<Scene> parked = context.GetParkedScene();
		const std::string prefab = context.GetEditScene()->GetName();
		const bool modified = context.IsSceneModified();
		// After the rows are drawn (m_Deferred): going back replaces the edited scene at once when nothing is unsaved, and the
		// rows of this frame are the prefab scene's, which is then released in the background.
		auto back = [this, &context, &runner, &commands]()
		{
			m_Deferred.push_back([this, &context, &runner, &commands]()
			{
				if (m_Shell)
					m_Shell->LeavePrefabEdit();
				else
					RunEditorCommandDeferred(runner, context, commands, "prefab.endEdit");
			});
		};

		// The buttons at the right, as wide as their labels in the current font.
		const char* saveLabel = "Save";
		const char* backLabel = "Back";
		const float buttonsWidth = UI::GetToolbarButtonWidth(Icons::Save, saveLabel) + UI::GetToolbarButtonWidth(Icons::ArrowLeft, backLabel)
			+ style.ItemInnerSpacing.x;
		const float left = ImGui::GetCursorPosX();
		const float right = left + ImGui::GetContentRegionAvail().x;

		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.Info, "%s", Icons::Package);
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		const std::string sceneName = parked->GetName() + (context.IsParkedSceneModified() ? "*" : "");
		if (UI::LinkButton("Hierarchy.Prefab.Scene", sceneName, nullptr, "Back to the scene (it kept its selection, views and undo history)"))
			back();
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		ImGui::TextColored(colors.TextSecondary, "%s", Icons::ChevronRight);
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
		const std::string prefabName = prefab + (modified ? "*" : "");
		ImGui::TextUnformatted(prefabName.c_str());
		ImGui::PopFont();
		UI::ItemProbe::Record("Hierarchy.Prefab.Name", true, 0, prefabName);
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
		{
			UI::Tooltip("Prefab edit mode: the prefab alone. Save writes it; Back returns to the scene, whose instances then take the "
				"changes they do not override (one undo step there).");
		}

		// Beside the names when they leave room, else on a row of their own under them (a narrow Hierarchy, long names, a large
		// UI scale): never over the names.
		const float namesEnd = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
		if (namesEnd + style.ItemSpacing.x <= right - buttonsWidth)
			ImGui::SameLine(right - buttonsWidth);
		else
			ImGui::SetCursorPosX(std::max(left, right - buttonsWidth));
		UI::ButtonStyle save;
		save.Enabled = modified;
		save.Primary = modified;
		if (UI::ToolbarButton("Hierarchy.Prefab.Save", Icons::Save, saveLabel, "Write the prefab (scene.save); its instances follow when you go back", save))
			RunEditorCommandDeferred(runner, context, commands, "scene.save");
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		const char* backTooltip = KeymapInput::WithShortcut("Back to the scene (unsaved changes of the prefab are asked about first)",
			KeymapActions::c_TogglePrefabEdit);
		if (UI::ToolbarButton("Hierarchy.Prefab.Back", Icons::ArrowLeft, backLabel, backTooltip))
			back();

		// The mode's band ends in the accent: everything below edits the prefab, not the scene.
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const float thickness = std::max(1.0f, std::round(style.FramePadding.y * 0.5f));
		ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(min.x, min.y), ImVec2(min.x + ImGui::GetContentRegionAvail().x, min.y + thickness),
			ImGui::GetColorU32(colors.Info));
		ImGui::Dummy(ImVec2(0.0f, thickness));
		ImGui::Spacing();
	}

	void SceneHierarchyPanel::DrawWorldStrip(EditorContext& context, const EditorCommandRegistry& commands)
	{
		const EditorWorld* world = context.GetWorld();
		if (!world || context.IsPlaying())
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const Ref<WorldAsset> asset = world->GetWorldAsset();
		const WorldStreamingStats stats = world->GetStreamer().GetStats();
		const size_t dirty = world->GetDirtyCells().size();

		// The world's name and its cells, with the map button at the right.
		const float mapButtonWidth = ImGui::GetFrameHeight();
		const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
		const float rightScreen = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.Accent, "%s", Icons::Globe);
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
		ImGui::TextUnformatted(asset ? asset->GetData().Name.c_str() : "World");
		ImGui::PopFont();
		UI::ItemProbe::Record("Hierarchy.WorldName", true, 0, asset ? std::string_view(asset->GetData().Name) : std::string_view("World"));
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
		{
			UI::Tooltip("This scene is the persistent scene of a world: the cells around the camera stream in and out as it "
				"moves, and saving writes only the cells that changed. Search \"l:Props\" or \"cell:3,-1\" to find a cell's entities.");
		}
		// The counts, as far as they fit before the map button (a narrow panel shows fewer; the cell map has them all).
		const float countsRight = rightScreen - mapButtonWidth - style.ItemSpacing.x;
		std::array<char, 64> text {};
		auto count = [&](float spacing, const ImVec4& color, const char* format, auto value)
		{
			std::snprintf(text.data(), text.size(), format, value);
			if (ImGui::GetItemRectMax().x + spacing + ImGui::CalcTextSize(text.data()).x > countsRight)
				return false;
			ImGui::SameLine(0.0f, spacing);
			ImGui::TextColored(color, "%s", text.data());
			return true;
		};
		bool shown = count(style.ItemSpacing.x, colors.TextSecondary, "%u cells loaded", stats.CellsLoaded);
		if (shown && stats.CellsLoading > 0)
			shown = count(style.ItemInnerSpacing.x, colors.Warning, "\xC2\xB7 %u loading", stats.CellsLoading);
		if (shown && dirty > 0)
			count(style.ItemInnerSpacing.x, colors.Warning, "\xC2\xB7 %zu unsaved", dirty);
		UI::ItemProbe::Record("Hierarchy.WorldCells");
		ImGui::SameLine(std::max(right - mapButtonWidth, ImGui::GetCursorPosX()));
		if (UI::IconButton("Hierarchy.CellMap", Icons::Map, "Show the cell map (Streaming panel, World)") && m_ShowCellMap)
			m_ShowCellMap();

		// The layer new top-level entities go into.
		const char* label = "Edit layer";
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.TextSecondary, "%s", label);
		ImGui::SameLine();
		const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
		const ImVec2 min = ImGui::GetCursorScreenPos();
		ImGui::SetNextItemWidth(width);
		const std::string& current = world->GetEditLayer();
		const bool open = ImGui::BeginCombo("##EditLayer", current.c_str());
		UI::ItemProbe::RecordRect("Hierarchy.EditLayer", min, ImVec2(min.x + width, min.y + ImGui::GetFrameHeight()), true, 0, current);
		if (!open && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
		{
			UI::Tooltip("Where new top-level entities go: Persistent keeps them in the persistent scene, which never streams out "
				"(cameras, lights, game managers); a layer puts them into its cell at their position (world.edit editLayer)");
		}
		if (!open)
		{
			ImGui::Spacing();
			return;
		}
		std::optional<std::string> picked;
		auto option = [&](const std::string& name)
		{
			const bool selected = name == current;
			UI::PushSelectionColors(selected);
			if (ImGui::Selectable(name.c_str(), selected))
				picked = name;
			UI::PopSelectionColors();
			UI::ItemProbe::Record("Hierarchy.EditLayer." + name, true, 0, name);
		};
		option(EditorWorld::c_PersistentLayer);
		if (asset)
		{
			for (const WorldLayer& layer : asset->GetData().Layers)
				option(layer.Name);
		}
		ImGui::EndCombo();
		if (picked && *picked != current)
			RunEditorCommand(context, commands, "world.edit", { { "editLayer", *picked } });
		ImGui::Spacing();
	}

	void SceneHierarchyPanel::SetSearch(std::string_view text)
	{
		m_FilterText = std::string(text);
		m_View.SetFilter(m_FilterText);
		m_ReloadSearch = true;
	}

	void SceneHierarchyPanel::DrawCreatePopup(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner)
	{
		m_CreateFilter.Begin("HierarchyCreateMenu");
		DrawCreateMenu(context, commands, runner, UUID::Null(), [this](std::function<void()> action) { m_Deferred.push_back(std::move(action)); }, std::nullopt,
			&m_CreateFilter);
		m_CreateFilter.End();
	}

	void SceneHierarchyPanel::DrawHeader(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		if (UI::ToolbarButton("Hierarchy.Create", Icons::Plus, nullptr, "Create an entity"))
			ImGui::OpenPopup("CreateEntity");
		if (ImGui::BeginPopup("CreateEntity"))
		{
			DrawCreatePopup(context, commands, runner);
			ImGui::EndPopup();
		}
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		const float collapseWidth = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
		if (UI::SearchField("Hierarchy.Search", m_FilterText, "Search", std::max(ImGui::GetContentRegionAvail().x - collapseWidth, ImGui::GetFrameHeight()),
			"Search by name; \"c:Light\" finds entities with a component, \"t:Enemy\" with a tag; in a world, \"l:Props\" those of a layer's "
			"cells (\"l:persistent\" the persistent scene's) and \"cell:3,-1\" one cell's. Terms combine.", m_ReloadSearch))
		{
			m_View.SetFilter(m_FilterText);
		}
		m_ReloadSearch = false;
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		if (UI::IconButton("Hierarchy.CollapseAll", Icons::ChevronsDownUp, "Collapse all", !m_View.IsFiltering()))
			m_View.CollapseAll();
		// Hidden for editing: how many, with the way back (Alt+H), so that nothing seems lost from the Scene view.
		const size_t hidden = context.GetViewport().GetVisibility().GetHiddenEntityCount();
		if (hidden > 0)
		{
			const std::string label = fmt::format("{} hidden", hidden);
			const std::string tooltip = fmt::format("{} {} hidden in the Scene view for editing (the game still shows {}). Click to show {} again and "
				"select {} ({})", hidden, hidden == 1 ? "entity is" : "entities are", hidden == 1 ? "it" : "them", hidden == 1 ? "it" : "them",
				hidden == 1 ? "it" : "them", KeymapInput::GetShortcutText(KeymapActions::c_Reveal));
			if (UI::Chip("Hierarchy.Reveal", Icons::EyeOff, label.c_str(), tooltip.c_str()))
				m_Deferred.push_back([&context, &commands]() { EditorActions::RevealHidden(context, commands); });
		}
		for (const std::string& unknown : m_View.GetUnknownComponents())
		{
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			ImGui::TextColored(UI::GetThemeColors().Warning, "No component is named like \"%s\"", unknown.c_str());
			ImGui::PopFont();
		}
	}

	void SceneHierarchyPanel::DrawEmptyScene(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize()));
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Display);
		const float iconWidth = ImGui::CalcTextSize(Icons::Layers).x;
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max((ImGui::GetContentRegionAvail().x - iconWidth) * 0.5f, 0.0f));
		ImGui::TextColored(colors.TextDisabled, "%s", Icons::Layers);
		ImGui::PopFont();
		// An empty scene shown while another one opens (a project's start scene) is about to be replaced: nothing is added to it.
		const bool opening = context.IsSceneLoading() && !context.IsPlaying();
		const char* title = opening ? "Opening the scene" : "The scene is empty";
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max((ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(title).x) * 0.5f, 0.0f));
		ImGui::TextUnformatted(title);
		ImGui::PopFont();
		const char* hint = opening ? "Its entities appear once it is open" : "Add something to start with:";
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max((ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(hint).x) * 0.5f, 0.0f));
		ImGui::TextColored(colors.TextSecondary, "%s", hint);
		if (opening)
			return;
		ImGui::Spacing();

		// Cube, Light and Camera, centered as a group.
		const std::vector<EntityPreset> presets = GetPresets();
		struct QuickAdd
		{
			const char* Id;
			const char* Preset;
			const char* Label;
		};
		constexpr QuickAdd c_QuickAdds[] = { { "Hierarchy.AddCube", "Cube", "Cube" }, { "Hierarchy.AddLight", "Directional Light", "Light" },
			{ "Hierarchy.AddCamera", "Camera", "Camera" } };
		float total = 0.0f;
		for (const QuickAdd& add : c_QuickAdds)
		{
			const EntityPreset* preset = FindPreset(presets, add.Preset);
			total += style.FramePadding.x * 2.0f + ImGui::CalcTextSize(preset ? preset->Icon : "").x + style.ItemInnerSpacing.x + ImGui::CalcTextSize(add.Label).x;
		}
		total += style.ItemSpacing.x * 2.0f;
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max((ImGui::GetContentRegionAvail().x - total) * 0.5f, 0.0f));
		bool first = true;
		for (const QuickAdd& add : c_QuickAdds)
		{
			const EntityPreset* preset = FindPreset(presets, add.Preset);
			if (!preset)
				continue;
			if (!first)
				ImGui::SameLine();
			first = false;
			const std::string tooltip = fmt::format("Create a {}", add.Preset);
			UI::ButtonStyle buttonStyle;
			buttonStyle.Active = true;
			if (UI::ToolbarButton(add.Id, preset->Icon, add.Label, tooltip.c_str(), buttonStyle))
			{
				const EntityPreset chosen = *preset;
				m_Deferred.push_back([&context, &commands, chosen]() { CreatePreset(context, commands, chosen, UUID::Null()); });
			}
		}

		// The rest of the panel takes drops and opens the creation menu.
		const ImVec2 available = ImGui::GetContentRegionAvail();
		ImGui::Dummy(ImVec2(std::max(available.x, 1.0f), std::max(available.y, ImGui::GetFrameHeight())));
		AcceptBackgroundDrops(context, commands, *context.GetActiveScene());
		if (ImGui::BeginPopupContextWindow("HierarchyBackground", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
		{
			DrawCreatePopup(context, commands, runner);
			ImGui::EndPopup();
		}
	}

	void SceneHierarchyPanel::DrawRows(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		if (!ImGui::BeginChild("Rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_None))
		{
			ImGui::EndChild();
			return;
		}
		// A drag that ended leaves nothing to carry.
		if (!ImGui::GetDragDropPayload())
			m_Dragged.clear();

		const std::vector<HierarchyRow>& rows = m_View.GetRows();
		const float rowHeight = ImGui::GetFrameHeight();
		if (m_ScrollToRow && *m_ScrollToRow < rows.size())
		{
			// Into view, centered when it has to move.
			const float y = static_cast<float>(*m_ScrollToRow) * rowHeight;
			const float height = ImGui::GetWindowHeight();
			if (y < ImGui::GetScrollY() || y + rowHeight > ImGui::GetScrollY() + height)
				ImGui::SetScrollY(std::max(y - (height - rowHeight) * 0.5f, 0.0f));
		}
		m_ScrollToRow.reset();

		if (rows.empty())
		{
			ImGui::TextColored(UI::GetThemeColors().TextSecondary, "Nothing matches \"%s\"", m_FilterText.c_str());
		}
		else
		{
			// Rows touch: their highlights form one column.
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, 0.0f));
			// Clicks select on release, so a row (selected or not) can be dragged; a selection box starts in the empty space.
			const ImGuiMultiSelectFlags flags = ImGuiMultiSelectFlags_ClearOnEscape | ImGuiMultiSelectFlags_ClearOnClickVoid | ImGuiMultiSelectFlags_BoxSelect1d
				| ImGuiMultiSelectFlags_SelectOnClickRelease;
			// The selection has a focus scope of its own (its ID): the rename field after it is outside the selection.
			ImGui::PushID("Selection");
			ImGuiMultiSelectIO* io = ImGui::BeginMultiSelect(flags, static_cast<int>(context.GetSelection().size()), static_cast<int>(rows.size()));
			ApplySelectionRequests(context, scene, *io);

			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(rows.size()), rowHeight);
			// The row a range selection starts from and the row being renamed are drawn even when out of view.
			if (const std::optional<size_t> source = FindSelectionRow(scene, io->RangeSrcItem))
				clipper.IncludeItemByIndex(static_cast<int>(*source));
			if (m_Rename.Entity.IsValid())
			{
				// An entity the rows do not show (the filter hides it) is not renamed.
				if (const std::optional<size_t> renamed = m_View.FindRow(m_Rename.Entity))
					clipper.IncludeItemByIndex(static_cast<int>(*renamed));
				else
					m_Rename = RenameState();
			}
			while (clipper.Step())
			{
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
					DrawRow(context, commands, runner, scene, static_cast<size_t>(row));
			}
			io = ImGui::EndMultiSelect();
			ApplySelectionRequests(context, scene, *io);
			ImGui::PopID();
			ImGui::PopStyleVar();
			DrawRenameField(context, commands);
		}

		// The space below the rows: drops go to the end of the top level, a right click creates entities, a click (no item)
		// clears the selection and a drag draws a selection box.
		const ImVec2 available = ImGui::GetContentRegionAvail();
		ImGui::Dummy(ImVec2(std::max(available.x, 1.0f), std::max(available.y, rowHeight)));
		AcceptBackgroundDrops(context, commands, scene);
		if (ImGui::BeginPopupContextWindow("HierarchyBackground", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
		{
			DrawCreatePopup(context, commands, runner);
			ImGui::EndPopup();
		}
		ImGui::EndChild();
	}

	void SceneHierarchyPanel::DrawRow(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene, size_t index)
	{
		const HierarchyRow& row = m_View.GetRows()[index];
		const entt::registry& registry = scene.GetRegistry();
		if (!registry.valid(row.Handle))
			return;
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const UUID id = row.ID;
		ImGui::PushID(reinterpret_cast<const char*>(&id), reinterpret_cast<const char*>(&id) + sizeof(UUID));

		const bool selected = context.IsSelected(id);
		const bool filtering = m_View.IsFiltering();
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + style.IndentSpacing * static_cast<float>(row.Depth));
		const ImVec2 itemPosition = ImGui::GetCursorScreenPos();
		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanFullWidth | ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_OpenOnArrow
			| ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_NoTreePushOnOpen;
		// While filtering, the rows are the matches with their ancestors: nothing to open or close.
		if (!row.HasChildren() || filtering)
			flags |= ImGuiTreeNodeFlags_Leaf;
		if (selected)
			flags |= ImGuiTreeNodeFlags_Selected;
		ImGui::SetNextItemSelectionUserData(ToSelectionData(row.Handle));
		if (row.HasChildren() && !filtering)
			ImGui::SetNextItemOpen(row.IsExpanded());
		UI::PushSelectionColors(selected);
		const bool open = ImGui::TreeNodeEx("##Row", flags);
		UI::PopSelectionColors();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		m_VisibleRows.push_back({ id, { min, max } });
		const float textX = itemPosition.x + ImGui::GetFontSize() + style.FramePadding.x * 2.0f;

		// Opened or closed with the arrow (Alt: the whole subtree), or the keyboard.
		const bool toggled = ImGui::IsItemToggledOpen();
		if (toggled && !filtering)
		{
			if (ImGui::GetIO().KeyAlt)
				m_View.SetSubtreeExpanded(scene, id, open);
			else
				m_View.SetExpanded(id, open);
		}
		if (!toggled && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && ImGui::GetIO().MousePos.x >= textX)
			BeginRename(id);

		// Dragged rows: the selection when a selected row is dragged, else the row.
		if (ImGui::BeginDragDropSource())
		{
			if (m_Dragged.empty())
				m_Dragged = selected ? HierarchyView::GetTopmostInHierarchyOrder(scene, context.GetSelection()) : std::vector<UUID> { id };
			ImGui::SetDragDropPayload(DragDrop::c_Entities, m_Dragged.data(), m_Dragged.size() * sizeof(UUID), ImGuiCond_Once);
			if (m_Dragged.size() == 1)
				ImGui::Text("%s  %s", UI::GetEntityIcon(registry, row.Handle), registry.get<NameComponent>(row.Handle).Name.c_str());
			else
				ImGui::Text("%s  %zu entities", Icons::Layers, m_Dragged.size());
			ImGui::EndDragDropSource();
		}
		AcceptRowDrops(context, commands, scene, index, min, max);
		DrawRowContextMenu(context, commands, runner, scene, row);

		// The eye at the right end (hidden in the Scene view for editing, Blender's eye; Active is in the row menu), the hand
		// before it (locked against picking in the view: shown while locked or under the mouse), the prefab badge before them,
		// then the name in what is left.
		const float button = ImGui::GetFrameHeight();
		const EditorVisibility& visibility = context.GetViewport().GetVisibility();
		const Entity rowEntity(row.Handle, &scene);
		const bool ownHidden = visibility.IsHidden(id);
		const bool hiddenWithParent = !ownHidden && visibility.IsHiddenInScene(rowEntity);
		// The eye used to be Active: on a row the game leaves out it says where Active went. A UI element inside a canvas hides
		// only from picking: the Scene view draws or leaves out whole canvases.
		std::string eyeTooltip = ownHidden ? "Show in the Scene view"
			: hiddenWithParent ? "Hidden with a parent: hide it too, or show the parent"
			: "Hide in the Scene view for editing, with its children (the game still shows it)";
		if (!registry.get<WorldTransformComponent>(row.Handle).ActiveInHierarchy)
			eyeTooltip += ". Inactive in the game too: Activate in this row's menu or the Inspector's checkbox turns it on";
		if (registry.all_of<UIRectComponent>(row.Handle) && !registry.all_of<UICanvasComponent>(row.Handle))
			eyeTooltip += ". A UI element still draws while its canvas shows: hide the canvas to hide it in the Scene view";
		if (RowButton("##Eye", ownHidden || hiddenWithParent ? Icons::EyeOff : Icons::Eye, ownHidden ? colors.TextSecondary : colors.TextDisabled,
			ImVec2(max.x - button, min.y), button, eyeTooltip.c_str()))
		{
			const nlohmann::json parameters = { { "entities", nlohmann::json::array({ UUIDToJson(id) }) }, { "hidden", !ownHidden } };
			m_Deferred.push_back([&context, &commands, parameters]() { RunEditorCommand(context, commands, "viewport.hide", parameters); });
		}
		float right = max.x - button;
		const bool ownLocked = visibility.IsLocked(id);
		const bool lockedWithParent = !ownLocked && visibility.IsLockedInScene(rowEntity);
		if (ownLocked || lockedWithParent || ImGui::IsMouseHoveringRect(min, max))
		{
			if (RowButton("##Lock", Icons::Hand, ownLocked ? colors.TextSecondary : colors.TextDisabled, ImVec2(right - button, min.y), button,
				ownLocked ? "Locked: clicks in the Scene view go through it. Click to unlock"
					: lockedWithParent ? "Locked with a parent: clicks in the Scene view go through it"
					: "Lock: clicks in the Scene view go through it to what is behind (the Hierarchy still selects it)"))
			{
				const nlohmann::json parameters = { { "entities", nlohmann::json::array({ UUIDToJson(id) }) }, { "locked", !ownLocked } };
				m_Deferred.push_back([&context, &commands, parameters]() { RunEditorCommand(context, commands, "viewport.lock", parameters); });
			}
		}
		right -= button;
		if (IsPrefabRoot(registry, row.Handle))
		{
			// The badge leads to the prefab (or model) the entity was made from: the Asset tab shows it. An instance whose
			// values differ from its prefab's is marked (PrefabSync caches that until the edits or the prefab change).
			const AssetHandle prefab = registry.get<PrefabInstanceComponent>(row.Handle).Prefab;
			const Entity instance(row.Handle, &scene);
			const bool modified = !context.IsPlaying() && context.GetPrefabSync().IsModified(context, instance);
			const bool outdated = modified && context.GetPrefabSync().IsOutdated(context, instance);
			const ImVec4& badgeColor = modified ? colors.Warning : colors.Info;
			// The tooltip's text is made only while it shows.
			const bool tooltipDue = ImGui::IsMouseHoveringRect(ImVec2(right - button, min.y), ImVec2(right, min.y + button));
			std::string tooltip;
			if (tooltipDue && outdated)
			{
				tooltip = fmt::format("An instance of {}, modified, and made from an older version of it: it missed the prefab's later changes (Revert takes "
					"them; Apply writes its values over them). Click to show the prefab.", GetAssetName(prefab));
			}
			else if (tooltipDue && modified)
			{
				tooltip = fmt::format("An instance of {}, modified: its values differ from the prefab's (Apply or Revert in its menu). Click to show the prefab.",
					GetAssetName(prefab));
			}
			else if (tooltipDue)
			{
				tooltip = fmt::format("An instance of {}: click to show it in the Asset tab", GetAssetName(prefab));
			}
			m_VisibleRows.back().Badge = outdated ? PrefabBadge::Outdated : modified ? PrefabBadge::Modified : PrefabBadge::Linked;
			if (RowButton("##Prefab", Icons::Package, badgeColor, ImVec2(right - button, min.y), button, tooltipDue ? tooltip.c_str() : nullptr))
			{
				m_Deferred.push_back([&context, prefab]()
				{
					if (!context.SetInspectedAsset(prefab))
						ST_WARN("The prefab this entity was made from ({}) is not an asset of the project", prefab.ToString());
				});
			}
			right -= button;
		}
		DrawRowName(scene, row, textX, right - style.ItemInnerSpacing.x, ownHidden || hiddenWithParent);
		ImGui::PopID();
	}

	void SceneHierarchyPanel::DrawRowName(Scene& scene, const HierarchyRow& row, float textX, float right, bool hiddenInView)
	{
		const entt::registry& registry = scene.GetRegistry();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 rowMin = m_VisibleRows.back().Rect.Min;
		const std::string& name = registry.get<NameComponent>(row.Handle).Name;

		if (m_Rename.Entity == row.ID)
		{
			// The field itself is drawn after the rows (DrawRenameField), outside the multi-selection, whose clicks and
			// keyboard moves it must not take part in.
			if (m_Rename.Focus)
				m_Rename.Text = name;
			m_RenameField = RowRect { ImVec2(textX, rowMin.y), ImVec2(std::max(right, textX + ImGui::GetFrameHeight() * 2.0f), rowMin.y + ImGui::GetFrameHeight()) };
			return;
		}

		// The icon and the name, clipped before the buttons at the right.
		const bool activeInHierarchy = registry.get<WorldTransformComponent>(row.Handle).ActiveInHierarchy;
		const bool prefab = registry.all_of<PrefabInstanceComponent>(row.Handle);
		ImVec4 textColor = colors.Text;
		if (!activeInHierarchy)
			textColor = colors.TextDisabled;
		else if ((m_View.IsFiltering() && !row.IsMatch()) || hiddenInView)
			textColor = colors.TextSecondary; // Hidden in the Scene view: greyed, as Blender's outliner does
		else if (prefab)
			textColor = colors.Info;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float textY = rowMin.y + style.FramePadding.y;
		const char* icon = UI::GetEntityIcon(registry, row.Handle);
		drawList->PushClipRect(ImVec2(textX, rowMin.y), ImVec2(std::max(right, textX), rowMin.y + ImGui::GetFrameHeight()), true);
		drawList->AddText(ImVec2(textX, textY), ImGui::GetColorU32(activeInHierarchy ? (prefab ? colors.Info : colors.TextSecondary) : colors.TextDisabled), icon);
		const float nameX = textX + ImGui::CalcTextSize(icon).x + style.ItemInnerSpacing.x * 1.5f;
		const char* shown = name.empty() ? "(unnamed)" : name.c_str();
		drawList->AddText(ImVec2(nameX, textY), ImGui::GetColorU32(name.empty() ? colors.TextSecondary : textColor), shown);
		drawList->PopClipRect();
	}

	void SceneHierarchyPanel::DrawRenameField(EditorContext& context, const EditorCommandRegistry& commands)
	{
		if (!m_RenameField)
			return;
		const RowRect field = *m_RenameField;
		m_RenameField.reset();
		const ImVec2 cursor = ImGui::GetCursorScreenPos();
		ImGui::SetCursorScreenPos(field.Min);
		ImGui::SetNextItemWidth(field.Max.x - field.Min.x);
		// Activated (on the next frame) rather than given the keyboard focus through navigation: a navigation move out of
		// the selection's scope makes ImGui clear the selection.
		if (m_Rename.Focus)
		{
			ImGui::ActivateItemByID(ImGui::GetID("##Rename"));
			m_Rename.Focus = false;
		}
		const bool entered = ImGui::InputText("##Rename", &m_Rename.Text, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
		UI::ItemProbe::Record("Hierarchy.Rename");
		if (ImGui::IsItemActive())
			m_Rename.Activated = true;
		if (entered)
			EndRename(context, commands, true);
		else if (m_Rename.Activated && ImGui::IsItemDeactivated())
			EndRename(context, commands, !ImGui::IsKeyPressed(ImGuiKey_Escape, false));
		ImGui::SetCursorScreenPos(cursor);
	}

	void SceneHierarchyPanel::EndRename(EditorContext& context, const EditorCommandRegistry& commands, bool commit)
	{
		const RenameState rename = std::move(m_Rename);
		m_Rename = RenameState();
		if (!commit)
			return;
		const Entity entity = context.GetActiveScene()->GetEntityByUUID(rename.Entity);
		if (!entity || entity.GetName() == rename.Text)
			return;
		const nlohmann::json parameters = { { "entity", UUIDToJson(rename.Entity) }, { "name", rename.Text } };
		m_Deferred.push_back([&context, &commands, parameters]() { RunEditorCommand(context, commands, "entity.rename", parameters); });
	}

	void SceneHierarchyPanel::DrawRowContextMenu(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene,
		const HierarchyRow& row)
	{
		if (!ImGui::BeginPopupContextItem("RowMenu"))
			return;
		EntityMenuHooks hooks;
		hooks.Rename = [this](UUID entity) { BeginRename(entity); };
		if (row.HasChildren() && !m_View.IsFiltering())
		{
			hooks.SetExpanded = [this, &scene](UUID entity, bool expanded) { m_View.SetSubtreeExpanded(scene, entity, expanded); };
		}
		DrawEntityMenuItems(context, commands, runner, scene, Entity(row.Handle, &scene),
			[this](std::function<void()> action) { m_Deferred.push_back(std::move(action)); }, "Hierarchy", m_Shell, hooks);
		ImGui::EndPopup();
	}

	void SceneHierarchyPanel::DrawEntityMenuItems(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene,
		Entity entity, const MenuSchedule& schedule, std::string_view probePrefix, EditorShell* shell, const EntityMenuHooks& hooks)
	{
		const UUID id = entity.GetUUID();
		const auto run = [&schedule](std::function<void()> action)
		{
			if (schedule)
				schedule(std::move(action));
			else
				action();
		};
		// An item recorded as "<probePrefix>.<probe>".
		const auto item = [probePrefix](const char* label, const char* shortcutAction, const char* probe, bool enabled = true)
		{
			const bool chosen = ImGui::MenuItem(label, shortcutAction ? KeymapInput::GetShortcutText(shortcutAction) : nullptr, false, enabled);
			UI::ItemProbe::Record(fmt::format("{}.{}", probePrefix, probe), enabled);
			return chosen;
		};
		const bool playing = context.IsPlaying();
		const bool several = context.GetSelection().size() > 1;
		if (hooks.Rename && item("Rename", KeymapActions::c_Rename, "Rename"))
			hooks.Rename(id);
		if (item("Duplicate", KeymapActions::c_Duplicate, "Duplicate"))
			run([&context, &commands]() { EditorActions::DuplicateSelection(context, commands); });
		if (item("Copy", KeymapActions::c_Copy, "Copy"))
			run([&context, &commands]() { EditorActions::CopySelection(context, commands); });
		if (item("Cut", KeymapActions::c_Cut, "Cut"))
			run([&context, &commands]() { EditorActions::CutSelection(context, commands); });
		if (item("Paste", KeymapActions::c_Paste, "Paste", EditorActions::CanPaste()))
			run([&context, &commands]() { EditorActions::Paste(context, commands); });
		ImGui::Separator();
		const bool selectOpen = ImGui::BeginMenu("Select");
		UI::ItemProbe::Record(fmt::format("{}.Select", probePrefix));
		if (selectOpen)
		{
			if (item("Children", nullptr, "SelectChildren", EditorActions::SelectionHasChildren(context)))
				run([&context]() { EditorActions::SelectChildren(context); });
			if (item("Hierarchy", nullptr, "SelectHierarchy"))
				run([&context]() { EditorActions::SelectHierarchy(context); });
			if (item("Parent", nullptr, "SelectParent", EditorActions::SelectionHasParent(context)))
				run([&context]() { EditorActions::SelectParent(context); });
			if (item("Linked (Prefab Instances)", KeymapActions::c_SelectLinked, "SelectLinked", EditorActions::SelectionHasPrefab(context)))
				run([&context, &commands]() { EditorActions::SelectLinked(context, commands); });
			const bool similarOpen = ImGui::BeginMenu("Similar");
			UI::ItemProbe::Record(fmt::format("{}.SelectSimilar", probePrefix));
			if (similarOpen)
			{
				for (const char* by : { "prefab", "mesh", "material", "tag" })
				{
					const std::string label = fmt::format("Same {}", by);
					if (item(label.c_str(), nullptr, by, EditorActions::CanSelectSimilar(context, by)))
						run([&context, &commands, by]() { EditorActions::SelectSimilar(context, commands, by); });
				}
				ImGui::EndMenu();
			}
			if (item("Deselect All", KeymapActions::c_DeselectAll, "DeselectAll"))
				run([&context]() { EditorActions::DeselectAll(context); });
			ImGui::EndMenu();
		}
		// Hiding and locking for editing (the Scene view only), and Active (the game's: neither simulated nor drawn).
		const bool active = !entity.HasComponent<InactiveComponent>();
		if (item(active ? "Deactivate" : "Activate", nullptr, "SetActive"))
		{
			nlohmann::json ids = nlohmann::json::array();
			for (const UUID selected : context.IsSelected(id) ? context.GetSelection() : std::vector<UUID> { id })
				ids.push_back(UUIDToJson(selected));
			const nlohmann::json parameters = { { "entities", std::move(ids) }, { "active", !active } };
			run([&context, &commands, parameters]() { RunEditorCommand(context, commands, "entity.setActive", parameters); });
		}
		if (item("Hide", KeymapActions::c_Hide, "Hide"))
			run([&context, &commands]() { EditorActions::HideSelection(context, commands, false); });
		if (item("Hide Unselected", KeymapActions::c_HideUnselected, "HideUnselected"))
			run([&context, &commands]() { EditorActions::HideSelection(context, commands, true); });
		if (item("Reveal Hidden", KeymapActions::c_Reveal, "Reveal", context.GetViewport().GetVisibility().GetHiddenEntityCount() > 0))
			run([&context, &commands]() { EditorActions::RevealHidden(context, commands); });
		if (item("Lock / Unlock Picking", nullptr, "Lock"))
			run([&context, &commands]() { EditorActions::ToggleLockSelection(context, commands); });
		if (item("Group", nullptr, "Group", !playing))
			run([&context, &commands, rename = hooks.Rename]() { EditorActions::GroupSelection(context, commands, rename); });
		if (item("Parent to Active", KeymapActions::c_ParentToActive, "ParentToActive", several))
			run([&context, &commands]() { EditorActions::ParentToActive(context, commands); });
		if (item("Clear Parent", KeymapActions::c_ClearParent, "ClearParent", EditorActions::SelectionHasParent(context)))
			run([&context, &commands]() { EditorActions::ClearParent(context, commands); });
		ImGui::Separator();
		// What is done to the selection first, as Blender's object menu has it; then what is made under the entity.
		const bool open = ImGui::BeginMenu("Create Child");
		UI::ItemProbe::Record(fmt::format("{}.CreateChild", probePrefix));
		if (open)
		{
			DrawCreateMenu(context, commands, runner, id, schedule);
			ImGui::EndMenu();
		}
		if (item("Create Empty Child", nullptr, "CreateEmptyChild"))
			run([&context, &commands]() { EditorActions::CreateEmptyChild(context, commands); });
		ImGui::Separator();
		DrawPrefabMenuItems(context, commands, scene, entity, schedule, probePrefix, shell);
		if (const AssetHandle model = shell ? BlenderActions::FindModel(context, entity) : UUID::Null(); model.IsValid())
		{
			const bool animationOpen = ImGui::BeginMenu("Animation");
			UI::ItemProbe::Record(fmt::format("{}.Animation", probePrefix));
			if (animationOpen)
			{
				BlenderActions::DrawModelItems(context, *shell, model, fmt::format("{}.Animation", probePrefix));
				ImGui::EndMenu();
			}
		}
		ImGui::Separator();
		// An emissive panel made a real light (lighting.makeAreaLight): a child Rect Light on its face, the panel tagged.
		const bool makesLight = !playing && entity.HasComponent<MeshRendererComponent>();
		if (item("Make Area Light", nullptr, "MakeAreaLight", makesLight))
		{
			const nlohmann::json parameters = { { "entity", UUIDToJson(id) } };
			run([&context, &commands, &runner, parameters]() { RunEditorCommandDeferred(runner, context, commands, "lighting.makeAreaLight", parameters); });
		}
		if (hooks.SetExpanded)
		{
			if (ImGui::MenuItem("Expand All"))
				hooks.SetExpanded(id, true);
			if (ImGui::MenuItem("Collapse All"))
				hooks.SetExpanded(id, false);
		}
		ImGui::Separator();
		if (item("Delete", KeymapActions::c_Delete, "Delete"))
			run([&context, &commands]() { EditorActions::DeleteSelection(context, commands); });
	}

	void SceneHierarchyPanel::DrawPrefabMenuItems(EditorContext& context, const EditorCommandRegistry& commands, Scene& scene, Entity entity,
		const MenuSchedule& schedule, std::string_view probePrefix, EditorShell* shell)
	{
		// The menu's items, recorded for UI tests as "<probePrefix>.Prefab.<Item>".
		auto item = [probePrefix](const char* label, const char* probe, bool enabled = true)
		{
			const bool chosen = ImGui::MenuItem(label, nullptr, false, enabled);
			UI::ItemProbe::Record(fmt::format("{}.Prefab.{}", probePrefix, probe), enabled);
			return chosen;
		};
		const UUID rowId = entity.GetUUID();
		const auto run = [&schedule](std::function<void()> action)
		{
			if (schedule)
				schedule(std::move(action));
			else
				action();
		};
		const bool playing = context.IsPlaying();
		const EditorAssetManager* assets = context.GetAssetManager();
		// Prefab edit mode: the entities would become an instance inside the prefab edited, which cannot hold one yet.
		const bool editingPrefab = context.IsEditingPrefab();
		const bool created = item("Create Prefab", "Create", assets && !playing && !editingPrefab);
		if (editingPrefab && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
			UI::Tooltip("Prefabs do not nest yet: go back to the scene (Back) to make a prefab of entities there");
		if (created)
		{
			// The selected entities (those below another selected one go with it), or the row's, as a prefab in Prefabs/ that
			// they become an instance of; the window asks first when that drops another prefab's links.
			const std::vector<UUID> roots = context.IsSelected(rowId) ? HierarchyView::GetTopmostInHierarchyOrder(scene, context.GetSelection())
				: std::vector<UUID> { rowId };
			const std::string& name = entity.GetName();
			const std::string path = CommandUtils::MakeUniqueAssetPath(*assets, "Prefabs", name, ".stprefab", "Prefab");
			run([&context, &commands, shell, roots, path]()
			{
				auto inspect = [&context](AssetHandle prefab) { context.SetInspectedAsset(prefab); };
				if (shell)
				{
					shell->RequestCreatePrefab(roots, path, inspect);
					return;
				}
				const nlohmann::json created = RunEditorCommand(context, commands, "prefab.create", { { "entities", ToJson(roots) }, { "path", path } });
				if (!created.is_object())
					return;
				if (const std::optional<UUID> prefab = UUIDFromJson(created.value("asset", nlohmann::json())))
					inspect(*prefab);
			});
		}

		const Entity root = PrefabInstances::FindInstanceRoot(entity);
		if (!root)
			return;
		const nlohmann::json instance = { { "entity", UUIDToJson(rowId) } };
		const bool isPrefab = AssetManager::GetAssetType(PrefabInstances::GetPrefab(root)) == AssetType::Prefab;
		// Prefab edit mode: the prefab alone, this scene parked behind it (Back in the breadcrumb returns).
		if (shell && item("Edit Prefab", "Edit", isPrefab && !playing && !context.IsSceneLoading()))
		{
			const AssetHandle prefab = PrefabInstances::GetPrefab(root);
			run([shell, prefab]() { shell->EditPrefab(prefab); });
		}
		// An outdated instance missed later changes of its prefab: its Apply says that it writes over them.
		const bool outdated = !playing && context.GetPrefabSync().IsOutdated(context, root);
		if (item(outdated ? "Apply to Prefab (Over Its Newer Changes)" : "Apply to Prefab", "Apply", isPrefab && !playing))
		{
			nlohmann::json parameters = instance;
			if (outdated)
				parameters["force"] = true;
			run([&context, &commands, parameters]() { RunEditorCommand(context, commands, "prefab.apply", parameters); });
		}
		if (item("Revert to Prefab", "Revert"))
			run([&context, &commands, instance]() { RunEditorCommand(context, commands, "prefab.revert", instance); });
		if (item("Unpack Prefab", "Unpack"))
			run([&context, &commands, instance]() { RunEditorCommand(context, commands, "prefab.unpack", instance); });
		if (item("Select Prefab Root", "SelectRoot", root.GetUUID() != rowId))
			run([&context, &commands, instance]() { RunEditorCommand(context, commands, "prefab.select", instance); });
		if (item("Show Prefab Asset", "ShowAsset"))
		{
			nlohmann::json parameters = instance;
			parameters["asset"] = true;
			run([&context, &commands, parameters]() { RunEditorCommand(context, commands, "prefab.select", parameters); });
		}
	}

	void SceneHierarchyPanel::AcceptRowDrops(EditorContext& context, const EditorCommandRegistry& commands, Scene& scene, size_t index, const ImVec2& min, const ImVec2& max)
	{
		if (!ImGui::BeginDragDropTarget())
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const HierarchyRow& row = m_View.GetRows()[index];
		const ImGuiDragDropFlags flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragDrop::c_Entities, flags))
		{
			std::vector<UUID> dragged(static_cast<size_t>(payload->DataSize) / sizeof(UUID));
			if (!dragged.empty())
				std::memcpy(dragged.data(), payload->Data, dragged.size() * sizeof(UUID));
			const float fraction = (ImGui::GetIO().MousePos.y - min.y) / std::max(max.y - min.y, 1.0f);
			const std::optional<HierarchyDropTarget> target = m_View.GetDropTarget(scene, index, fraction, dragged);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float thickness = std::max(1.0f, std::round(style.FramePadding.y * 0.5f));
			if (!target)
			{
				// Onto itself or one of its descendants.
				ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
			}
			else if (target->Zone == HierarchyDropZone::Inside)
			{
				drawList->AddRectFilled(min, max, ImGui::GetColorU32(UI::WithAlpha(colors.Accent, 0.18f)));
				drawList->AddRect(min, max, ImGui::GetColorU32(colors.Accent), 0.0f, thickness);
			}
			else
			{
				// A line where the entities go, indented to the depth they will have.
				const bool intoRow = target->Parent == row.ID;
				const float x = min.x + style.IndentSpacing * static_cast<float>(row.Depth + (intoRow ? 1u : 0u)) + style.FramePadding.x;
				const float y = target->Zone == HierarchyDropZone::Before ? min.y : max.y;
				drawList->AddLine(ImVec2(x, y), ImVec2(max.x, y), ImGui::GetColorU32(colors.Accent), thickness * 2.0f);
				drawList->AddCircleFilled(ImVec2(x, y), thickness * 2.0f, ImGui::GetColorU32(colors.Accent));
			}
			if (target && payload->IsDelivery())
			{
				const nlohmann::json parameters = { { "entities", ToJson(dragged) },
					{ "parent", target->Parent.IsValid() ? UUIDToJson(target->Parent) : nlohmann::json(nullptr) }, { "index", target->Index } };
				// Dropped into a collapsed entity: open it, so the entities stay in view.
				if (target->Parent.IsValid())
					m_View.SetExpanded(target->Parent, true);
				m_Deferred.push_back([&context, &commands, parameters]() { RunEditorCommand(context, commands, "entity.setParent", parameters); });
			}
		}
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragDrop::c_Asset); payload && payload->DataSize == static_cast<int>(sizeof(AssetHandle)))
		{
			AssetHandle asset = UUID::Null();
			std::memcpy(&asset, payload->Data, sizeof(AssetHandle));
			const AssetType type = AssetManager::GetAssetType(asset);
			if (type == AssetType::Prefab || type == AssetType::Model)
			{
				const UUID parent = row.ID;
				m_View.SetExpanded(parent, true);
				m_Deferred.push_back([&context, &commands, asset, parent]() { EditorActions::InstantiatePrefab(context, commands, asset, parent); });
			}
			else
			{
				ST_WARN("Only prefabs and models can be dropped into the hierarchy ({} is a {})", asset.ToString(), AssetTypeToString(type));
			}
		}
		ImGui::EndDragDropTarget();
	}

	void SceneHierarchyPanel::AcceptBackgroundDrops(EditorContext& context, const EditorCommandRegistry& commands, Scene& scene)
	{
		if (!ImGui::BeginDragDropTarget())
			return;
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragDrop::c_Entities))
		{
			std::vector<UUID> dragged(static_cast<size_t>(payload->DataSize) / sizeof(UUID));
			if (!dragged.empty())
				std::memcpy(dragged.data(), payload->Data, dragged.size() * sizeof(UUID));
			// To the end of the top level, in hierarchy order.
			const std::vector<UUID> moving = HierarchyView::GetTopmostInHierarchyOrder(scene, dragged);
			if (!moving.empty())
			{
				const nlohmann::json parameters = { { "entities", ToJson(moving) }, { "parent", nullptr } };
				m_Deferred.push_back([&context, &commands, parameters]() { RunEditorCommand(context, commands, "entity.setParent", parameters); });
			}
		}
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragDrop::c_Asset); payload && payload->DataSize == static_cast<int>(sizeof(AssetHandle)))
		{
			AssetHandle asset = UUID::Null();
			std::memcpy(&asset, payload->Data, sizeof(AssetHandle));
			const AssetType type = AssetManager::GetAssetType(asset);
			if (type == AssetType::Prefab || type == AssetType::Model)
			{
				// At the top level, resting on what lies under the view's pivot.
				m_Deferred.push_back([&context, &commands, asset]() { EditorActions::InstantiatePrefab(context, commands, asset); });
			}
			else
			{
				ST_WARN("Only prefabs and models can be dropped into the hierarchy ({} is a {})", asset.ToString(), AssetTypeToString(type));
			}
		}
		ImGui::EndDragDropTarget();
	}

	std::optional<size_t> SceneHierarchyPanel::FindSelectionRow(const Scene& scene, ImGuiSelectionUserData data) const
	{
		if (data < 0 || data > static_cast<ImGuiSelectionUserData>(std::numeric_limits<entt::id_type>::max()))
			return std::nullopt;
		const entt::entity handle = static_cast<entt::entity>(static_cast<entt::id_type>(data));
		const entt::registry& registry = scene.GetRegistry();
		const IDComponent* id = registry.valid(handle) ? registry.try_get<IDComponent>(handle) : nullptr;
		return id ? m_View.FindRow(id->ID) : std::nullopt;
	}

	void SceneHierarchyPanel::ApplySelectionRequests(EditorContext& context, const Scene& scene, const ImGuiMultiSelectIO& io)
	{
		const std::vector<HierarchyRow>& rows = m_View.GetRows();
		if (io.Requests.Size == 0 || rows.empty())
			return;
		// While filtering, the ancestors shown dimmed for context are not what was searched for: selecting all rows or a range
		// of rows (Ctrl+A, Shift+click, a box) takes the matches only, so a search by component selects exactly the entities
		// to edit together (and Delete never takes a context row with all its descendants). A context row clicked on its own
		// is selected.
		const bool filtering = m_View.IsFiltering();
		std::vector<UUID> selection = context.GetSelection();
		for (const ImGuiSelectionRequest& request : io.Requests)
		{
			if (request.Type == ImGuiSelectionRequestType_SetAll)
			{
				selection.clear();
				if (request.Selected)
				{
					for (const HierarchyRow& row : rows)
					{
						if (!filtering || row.IsMatch())
							selection.push_back(row.ID);
					}
				}
				continue;
			}
			if (request.Type != ImGuiSelectionRequestType_SetRange)
				continue;
			// The ends are entities: their rows now (rows may have appeared above the first since it was clicked). An end
			// whose row is gone (collapsed away, deleted) leaves the range at the other one.
			std::optional<size_t> first = FindSelectionRow(scene, request.RangeFirstItem);
			std::optional<size_t> last = FindSelectionRow(scene, request.RangeLastItem);
			if (!first && !last)
				continue;
			if (!first)
				first = last;
			if (!last)
				last = first;
			const size_t begin = std::min(*first, *last);
			const size_t end = std::max(*first, *last);
			std::vector<UUID> range;
			range.reserve(end - begin + 1);
			for (size_t row = begin; row <= end; row++)
			{
				if (!filtering || rows[row].IsMatch() || begin == end)
					range.push_back(rows[row].ID);
			}
			// Selected rows move to the end in the order the range was made, so the row clicked last is the primary selection.
			if (request.RangeDirection < 0)
				std::reverse(range.begin(), range.end());
			const std::unordered_set<UUID> inRange(range.begin(), range.end());
			std::erase_if(selection, [&inRange](UUID id) { return inRange.contains(id); });
			if (request.Selected)
				selection.insert(selection.end(), range.begin(), range.end());
		}
		context.SetSelection(std::move(selection));
		m_SelectionFromPanel = true;
	}

}
