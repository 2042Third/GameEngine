#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/SceneEdit.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>

// lighting.addPlanarReflection and lighting.fitPlanarReflection: a Planar Reflection laid on a flat face of a mesh, as large as the
// face (PlanarReflectionFit), in one undo step.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// What a command waits with while the surface's mesh loads. The poll checks the scene and its entities every frame.
		struct FitRequest
		{
			std::weak_ptr<Scene> EditScene;
			UUID Plane = UUID::Null();   // lighting.fitPlanarReflection's; null: one is made
			UUID Surface = UUID::Null(); // Null: the one found at the point, or none
			PlanarReflectionFit::FaceChoice Choice;
			std::string Name;
			bool Named = false;
		};

		std::optional<glm::vec3> ReadOptionalVec3(CommandArguments& arguments, const nlohmann::json& parameters, const char* name)
		{
			const auto value = parameters.find(name);
			if (value == parameters.end() || value->is_null())
				return std::nullopt;
			const std::optional<glm::vec3> read = ReadVec3(*value);
			if (!read)
				arguments.SetError(fmt::format("Parameter '{}': an array of three finite numbers [x, y, z]", name));
			return read;
		}

		nlohmann::json DescribePlane(Scene& scene, Entity entity, Entity surface)
		{
			nlohmann::json value = { { "entity", UUIDToJson(entity.GetUUID()) }, { "fitted", static_cast<bool>(surface) },
				{ "surface", surface ? UUIDToJson(surface.GetUUID()) : nlohmann::json(nullptr) } };
			PlanarReflectionOrder::Plane plane;
			if (PlanarReflectionOrder::MakePlane(scene.GetWorldTransform(entity), entity.GetComponent<PlanarReflectionComponent>().Size, plane))
			{
				value["center"] = { plane.Center.x, plane.Center.y, plane.Center.z };
				value["normal"] = { plane.Normal.x, plane.Normal.y, plane.Normal.z };
				value["size"] = { 2.0f * glm::length(plane.HalfX), 2.0f * glm::length(plane.HalfZ) };
			}
			const PlanarReflectionFit::SurfaceReport report = PlanarReflectionFit::JudgeSurface(scene, entity);
			const auto toJson = [](const std::string& text) { return text.empty() ? nlohmann::json(nullptr) : nlohmann::json(text); };
			value["existing"] = false;
			value["problem"] = toJson(PlanarReflectionFit::Describe(report));
			value["hint"] = toJson(PlanarReflectionFit::DescribeEdge(report));
			return value;
		}

		// A default rectangle facing `up` at the point, for a place without a surface.
		EditorCommandResult PlaceUnfitted(EditorContext& context, Scene& scene, const FitRequest& request)
		{
			const glm::vec3 up = request.Choice.Direction.value_or(glm::vec3(0.0f, 1.0f, 0.0f));
			SceneEditTransaction transaction(scene, fmt::format("Create {}", SceneEdit::QuoteName(request.Name)), {});
			Entity entity = scene.CreateEntity(request.Name);
			if (!entity)
				return RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities), EditorCommandError::Failed);
			transaction.TrackCreated(entity.GetUUID());
			if (!request.Named)
				SceneEdit::MakeNameUnique(scene, entity);
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Translation = *request.Choice.Point;
			transform.Rotation = glm::quat(glm::vec3(0.0f, 1.0f, 0.0f), up); // The shortest turn from +Y
			entity.MarkModified<TransformComponent>();
			entity.AddComponent<PlanarReflectionComponent>();
			nlohmann::json value = DescribePlane(scene, entity, Entity());
			return FinishEdit(context, transaction, std::move(value));
		}

		// Nullopt while the surface's mesh loads.
		std::optional<EditorCommandResult> PollFit(EditorContext& context, const FitRequest& request)
		{
			const Ref<Scene> scene = request.EditScene.lock();
			if (!scene || scene != context.GetEditScene())
				return EditorCommandResult::Fail("The scene changed before the surface's mesh had loaded; nothing was changed");
			if (context.IsPlaying())
				return EditorCommandResult::Fail("Play started before the surface's mesh had loaded; nothing was changed (run it again once stopped)");
			std::string editable;
			if (!context.CheckSceneEditable(&editable))
				return EditorCommandResult::Fail(std::move(editable));

			PlanarReflectionFit::FaceChoice choice = request.Choice;
			Entity surface = request.Surface.IsValid() ? scene->GetEntityByUUID(request.Surface) : Entity();
			if (request.Surface.IsValid() && !surface)
				return EditorCommandResult::Fail("The surface was deleted before its mesh had loaded; nothing was changed");
			Entity plane;
			PlanarReflectionOrder::Plane shape; // Of a plane that is made: a point
			shape.HalfX = shape.HalfZ = glm::vec3(0.0f);
			if (request.Plane.IsValid())
			{
				plane = scene->GetEntityByUUID(request.Plane);
				if (!plane || !plane.HasComponent<PlanarReflectionComponent>())
					return EditorCommandResult::Fail("The planar reflection was deleted before the surface's mesh had loaded; nothing was changed");
				const glm::mat4 world = scene->GetWorldTransform(plane);
				if (!PlanarReflectionOrder::MakePlane(world, plane.GetComponent<PlanarReflectionComponent>().Size, shape))
				{
					// One without an area is fitted from where it stands, by its +Y axis.
					shape.Center = glm::dvec3(world[3]);
					const float length = glm::length(glm::vec3(world[1]));
					if (std::isfinite(length) && length > 0.0f)
						shape.Normal = glm::vec3(world[1]) / length;
				}
				choice.Point = glm::vec3(shape.Center);
				choice.Direction = shape.Normal;
			}
			else if (choice.Point)
			{
				shape.Center = glm::dvec3(*choice.Point);
				shape.Normal = choice.Direction.value_or(glm::vec3(0.0f, 1.0f, 0.0f));
			}
			if (!surface)
			{
				const std::optional<PlanarReflectionFit::NearSurface> found = PlanarReflectionFit::FindSurface(*scene, glm::vec3(shape.Center), shape.Normal,
					shape.HalfX, shape.HalfZ);
				if (!found && !plane)
					return PlaceUnfitted(context, *scene, request);
				if (!found)
				{
					return EditorCommandResult::Fail(fmt::format("No surface lies within {} m of '{}' along its green axis: move it onto the floor, the wall or the water it "
						"is for, or name the surface", PlanarReflectionFit::c_SearchDistance, plane.GetName()));
				}
				surface = found->Surface;
				choice.Point = found->Point;
				choice.Direction = found->Normal;
			}

			const Entity parent = plane ? plane.GetParent() : surface;
			const PlanarReflectionComponent component = plane ? plane.GetComponent<PlanarReflectionComponent>() : PlanarReflectionComponent();
			PlanarReflectionFit::Result fit = PlanarReflectionFit::FitToSurface(*scene, surface, parent, choice, component);
			if (!fit.Face && !fit.Loading && plane && choice.Direction)
			{
				// A plane turned away from every face of the surface it is given takes the nearest.
				choice.Direction.reset();
				fit = PlanarReflectionFit::FitToSurface(*scene, surface, parent, choice, component);
			}
			if (fit.Loading)
				return std::nullopt;
			if (!fit.Face)
				return EditorCommandResult::Fail(std::move(fit.Error));

			if (plane)
			{
				SceneEditTransaction transaction(*scene, fmt::format("Fit {} to Surface", SceneEdit::QuoteName(plane.GetName())), {});
				transaction.Track(plane.GetUUID());
				PlanarReflectionFit::Apply(plane, *fit.Face);
				nlohmann::json value = DescribePlane(*scene, plane, surface);
				return FinishEdit(context, transaction, std::move(value));
			}
			// A second mirror on the same face would show nothing new and take one of the few that are drawn.
			if (const Entity existing = PlanarReflectionFit::FindCovering(*scene, surface, *fit.Face))
			{
				nlohmann::json value = DescribePlane(*scene, existing, surface);
				value["existing"] = true;
				return EditorCommandResult::Ok(std::move(value));
			}
			const std::string name = request.Name;
			SceneEditTransaction transaction(*scene, fmt::format("Create {}", SceneEdit::QuoteName(name)), {});
			transaction.Track(surface.GetUUID());
			plane = scene->CreateChildEntity(surface, name);
			if (!plane)
				return RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities), EditorCommandError::Failed);
			transaction.TrackCreated(plane.GetUUID());
			if (!request.Named)
				SceneEdit::MakeNameUnique(*scene, plane);
			plane.AddComponent<PlanarReflectionComponent>();
			PlanarReflectionFit::Apply(plane, *fit.Face);
			nlohmann::json value = DescribePlane(*scene, plane, surface);
			return FinishEdit(context, transaction, std::move(value));
		}

		EditorCommandResult RunFit(EditorContext& context, FitRequest request)
		{
			if (std::optional<EditorCommandResult> result = PollFit(context, request))
				return std::move(*result);
			return EditorCommandResult::Defer([request = std::move(request)](EditorContext& pollContext) -> std::optional<EditorCommandResult>
			{
				return PollFit(pollContext, request);
			});
		}

	}

	void RegisterPlanarReflectionCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "lighting.addPlanarReflection",
			"Adds a mirror: a Planar Reflection laid on a flat face of a mesh and as large as the face (a mirror's glass, a floor, a lake's water), as a child of "
			"the mesh's entity. Which face: with `point` the one nearest it, else the largest; `direction` keeps to faces that look within 60 degrees of it "
			"([0, 1, 0] for a floor), `viewer` to those turned toward a position. Without `surface` the mesh found within a meter of `point` "
			"along `direction` (default up) is taken; where there is none, a 10 x 10 m rectangle is put at the point, facing the direction (fitted false). A face that "
			"has a mirror already keeps it: nothing changes and the answer is that one (existing true). The surface needs an opaque, smooth material (roughness 0 to "
			"about 0.35; metallic 1 for a true mirror, which Builtin/Mirror is): `problem` says when it shows nothing. The reflection ends sharply at the face's edges, but "
			"where another smooth surface goes on beside it Blend Distance keeps its fade, and where a rougher one does Max Roughness is lowered to leave it out. Each mirror in view draws the scene again (editor.perf's renderStats.planes has each one's state and GPU time); graphics "
			"quality says how many show at once. Waits while the mesh loads; fails, changing nothing, on an entity without a mesh, a "
			"character or no face that way, or while playing. One undo step. Returns {entity, fitted, surface, existing, center, normal, size (meters in the world), "
			"problem (null or what keeps the surface from showing it, and what to do), hint (null or that its surface goes on beyond it)}.",
			ObjectSchema({ { "surface", EntitySchema("The entity whose mesh to lay it on (with a Mesh Renderer)") },
				{ "point", Vec3Schema("A world position on or near the face") },
				{ "direction", Vec3Schema("The way the mirror looks, in the world (any length but 0)") },
				{ "viewer", Vec3Schema("A world position the mirror is seen from, for a surface with faces on more sides") },
				{ "name", StringSchema("The entity's name (default 'Planar Reflection', numbered as copies are when the scene has one)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.addPlanarReflection changes the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				FitRequest request;
				request.EditScene = scene;
				const Entity surface = arguments.FindEntity(*scene, "surface");
				request.Choice.Point = ReadOptionalVec3(arguments, parameters, "point");
				request.Choice.Direction = ReadOptionalVec3(arguments, parameters, "direction");
				request.Choice.Viewer = ReadOptionalVec3(arguments, parameters, "viewer");
				request.Named = parameters.contains("name");
				request.Name = arguments.GetString("name", "Planar Reflection");
				if (request.Choice.Direction)
				{
					const float length = glm::length(*request.Choice.Direction);
					if (std::isfinite(length) && length > 1.0e-6f)
						*request.Choice.Direction /= length;
					else
						arguments.SetError("Parameter 'direction': a direction needs a length");
				}
				if (arguments.IsValid() && !surface && !request.Choice.Point)
					arguments.SetError("Pass 'surface' (the entity to lay it on) or 'point' (a place on a surface)");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (surface)
				{
					const MeshRendererComponent* renderer = surface.TryGetComponent<MeshRendererComponent>();
					if (!renderer || !renderer->Mesh.IsValid())
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'surface': '{}' has no Mesh Renderer with a mesh", surface.GetName()));
					request.Surface = surface.GetUUID();
				}
				return RunFit(context, std::move(request));
			} }));

		registry.Register(MayDefer({ "lighting.fitPlanarReflection",
			"Fit to Surface: lays a Planar Reflection on the surface it stands at and makes it as large as the surface's flat face: position, "
			"rotation, scale 1 and Size. Blend Distance and Max Roughness are fitted too while they are the defaults (or 0, a fit's Blend Distance): no fade where the "
			"face is one plane and nothing smooth goes on beside it, a lower Max Roughness that leaves a rougher neighbor out; other values stay. The surface is the "
			"mesh nearest its plane within a meter along its green axis, or `surface`; fit again after the surface was moved or resized. Waits while the mesh loads; fails, "
			"changing nothing, when there is no surface, or while playing. One undo step, none when it fits already. Returns what lighting.addPlanarReflection "
			"does.",
			ObjectSchema({ { "entity", EntitySchema("The mirror: an entity with a PlanarReflection component") },
				{ "surface", EntitySchema("The entity whose mesh to lay it on (default: the nearest)") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.fitPlanarReflection changes the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				const Entity plane = arguments.GetEntity(*scene, "entity");
				const Entity surface = arguments.FindEntity(*scene, "surface");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!plane.HasComponent<PlanarReflectionComponent>())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'entity': '{}' has no PlanarReflection component", plane.GetName()));
				if (surface && !surface.HasComponent<MeshRendererComponent>())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'surface': '{}' has no Mesh Renderer with a mesh", surface.GetName()));
				FitRequest request;
				request.EditScene = scene;
				request.Plane = plane.GetUUID();
				request.Surface = surface ? surface.GetUUID() : UUID::Null();
				return RunFit(context, std::move(request));
			} }));
	}

}
