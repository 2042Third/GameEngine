#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/SceneEdit.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>

// lighting.addMirror (the Create menu's Mirror): a mirror to hang on a wall in one undo step, a thin plate of the built-in Mirror
// material with the Planar Reflection that makes it show the room.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		constexpr glm::vec2 c_DefaultSize = glm::vec2(1.0f, 1.6f); // Meters: one a person sees themselves in
		constexpr float c_SmallestSize = 0.01f;
		constexpr float c_LargestSize = 1'000.0f;
		constexpr float c_Thickness = 0.02f;

		struct MirrorRequest
		{
			std::weak_ptr<Scene> EditScene;
			glm::vec3 Point = glm::vec3(0.0f);
			glm::vec3 Direction = glm::vec3(0.0f, 0.0f, 1.0f); // Unit length
			glm::vec2 Size = c_DefaultSize;
			std::string Name;
			bool Named = false;
		};

		// Nullopt while the plate's mesh loads, which the reflection is fitted to.
		std::optional<EditorCommandResult> PollMirror(EditorContext& context, const MirrorRequest& request)
		{
			const Ref<Scene> scene = request.EditScene.lock();
			if (!scene || scene != context.GetEditScene())
				return EditorCommandResult::Fail("The scene changed before the mirror was added; nothing was changed");
			if (context.IsPlaying())
				return EditorCommandResult::Fail("Play started before the mirror was added; nothing was changed (run it again once stopped)");
			std::string error;
			if (!context.CheckSceneEditable(&error))
				return EditorCommandResult::Fail(std::move(error));
			if (!AssetManager::GetAsset<Mesh>(BuiltinAssets::CubeMesh))
				return std::nullopt;

			const std::string full = fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities);
			if (scene->GetRegistryEntityCount() + 2 > Scene::c_MaxEntities)
				return EditorCommandResult::Fail(full);
			SceneEditTransaction transaction(*scene, fmt::format("Create {}", SceneEdit::QuoteName(request.Name)), {});
			Entity plate = scene->CreateEntity(request.Name);
			if (!plate)
				return RollBackEdit(transaction, full, EditorCommandError::Failed);
			transaction.TrackCreated(plate.GetUUID());
			if (!request.Named && SceneEdit::MakeNameUnique(*scene, plate))
				transaction.SetName(fmt::format("Create {}", SceneEdit::QuoteName(plate.GetName())));
			// The plate's Z looks out of the wall, its Y up the wall (on a floor or a ceiling, away along -Z); its back lies on the wall.
			const glm::vec3 up = std::abs(request.Direction.y) > 0.999f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
			TransformComponent& transform = plate.GetComponent<TransformComponent>();
			transform.Translation = request.Point + request.Direction * (0.5f * c_Thickness);
			transform.Rotation = Math::LookRotation(-request.Direction, up);
			transform.Scale = glm::vec3(request.Size, c_Thickness);
			plate.MarkModified<TransformComponent>();
			MeshRendererComponent surface;
			surface.Mesh = BuiltinAssets::CubeMesh;
			surface.Material = BuiltinAssets::MirrorMaterial;
			plate.AddComponent<MeshRendererComponent>(surface);
			Entity reflection = scene->CreateChildEntity(plate, "Planar Reflection");
			if (!reflection)
				return RollBackEdit(transaction, full, EditorCommandError::Failed);
			transaction.TrackCreated(reflection.GetUUID());
			const PlanarReflectionComponent& component = reflection.AddComponent<PlanarReflectionComponent>();
			PlanarReflectionFit::FaceChoice front;
			front.Direction = request.Direction;
			const PlanarReflectionFit::Result fit = PlanarReflectionFit::FitToSurface(*scene, plate, plate, front, component);
			if (!fit.Face)
				return RollBackEdit(transaction, fmt::format("The mirror cannot be laid on its plate: {}", fit.Error), EditorCommandError::Failed);
			PlanarReflectionFit::Apply(reflection, *fit.Face);
			return FinishEdit(context, transaction, { { "entity", UUIDToJson(plate.GetUUID()) }, { "reflection", UUIDToJson(reflection.GetUUID()) } });
		}

	}

	void RegisterMirrorCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "lighting.addMirror",
			"Adds a mirror to hang on a wall (the Scene view's Shift+A > Mirror): a plate 2 cm thick of the built-in Mirror material, 1 x 1.6 m or `size`, its "
			"back on `point`, with a Planar Reflection as its child that shows the room in it and moves and scales with it. To make a surface that is there "
			"already reflect (a polished floor) use lighting.addPlanarReflection; for water lighting.addWater. Fails, changing nothing, while playing. One undo "
			"step. Returns {entity, reflection}.",
			ObjectSchema({ { "point", Vec3Schema("World position on the wall: the middle of the mirror's back") },
				{ "direction", Vec3Schema("The way the mirror looks, out of the wall, in the world (any length but 0; default [0, 0, 1])") },
				{ "size", { { "type", "array" }, { "items", { { "type", "number" }, { "minimum", c_SmallestSize }, { "maximum", c_LargestSize } } }, { "minItems", 2 }, { "maxItems", 2 },
					{ "description", "Width and height in meters (default [1, 1.6])" } } },
				{ "name", StringSchema("The mirror's name (default 'Mirror', numbered as copies are when the scene has one)") } }, { "point" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.addMirror changes the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				CommandArguments arguments(parameters);
				MirrorRequest request;
				request.EditScene = context.GetEditScene();
				request.Named = parameters.contains("name");
				request.Name = arguments.GetString("name", "Mirror");
				if (const std::optional<glm::vec3> point = arguments.Has("point") ? ReadVec3(parameters["point"]) : std::nullopt)
					request.Point = *point;
				else
					arguments.SetError("Parameter 'point' must be three finite numbers");
				if (arguments.Has("direction"))
				{
					const std::optional<glm::vec3> direction = ReadVec3(parameters["direction"]);
					const float length = direction ? glm::length(*direction) : 0.0f;
					if (std::isfinite(length) && length > 1.0e-6f)
						request.Direction = *direction / length;
					else
						arguments.SetError("Parameter 'direction' must be three finite numbers, not all 0");
				}
				if (arguments.Has("size"))
				{
					const nlohmann::json& size = parameters["size"];
					const bool numbers = size.is_array() && size.size() == 2 && size[0].is_number() && size[1].is_number();
					request.Size = numbers ? glm::vec2(size[0].get<float>(), size[1].get<float>()) : glm::vec2(0.0f);
					// Comparisons that a NaN fails
					if (!(request.Size.x >= c_SmallestSize && request.Size.y >= c_SmallestSize && request.Size.x <= c_LargestSize && request.Size.y <= c_LargestSize))
						arguments.SetError(fmt::format("Parameter 'size' must be two numbers from {} to {} (meters wide and high)", c_SmallestSize, c_LargestSize));
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (std::optional<EditorCommandResult> result = PollMirror(context, request))
					return std::move(*result);
				return EditorCommandResult::Defer([request = std::move(request)](EditorContext& pollContext) { return PollMirror(pollContext, request); });
			} }));
	}

}
