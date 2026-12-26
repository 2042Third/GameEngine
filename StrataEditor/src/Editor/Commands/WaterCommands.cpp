#include "Editor/AssetFileAction.h"
#include "Editor/BoxResize.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/SceneEdit.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

// lighting.addWater (the Create menu's Water): a rippling lake in one undo step, with the project material and the Planar Reflection
// that make it one.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		constexpr float c_DefaultSize = 20.0f; // Meters along a side
		constexpr float c_LargestSize = 10'000.0f;
		constexpr float c_SmallestScale = 1.0e-6f; // Of a parent's axis; below it the parent has no size to go by
		// How far above the top of a parent that draws something the lake lies: a puddle's depth, so that the ground does not show through
		// in patches.
		constexpr float c_Depth = 0.05f;
		// From how far a lake still mirrors: farther than an indoor plane's default, as open water shows from everywhere. Meters.
		constexpr float c_MirrorDistance = 500.0f;

		struct WaterRequest
		{
			std::weak_ptr<Scene> EditScene;
			UUID Parent = UUID::Null();
			std::optional<glm::vec3> Translation; // Null: the origin, or the top of the parent
			glm::vec2 Size = glm::vec2(c_DefaultSize);
			std::string Name;
			bool Named = false;
		};

		// Water as the first lake of a project gets it: dark, as clear water over a deep bed is seen, with a light breeze on it.
		MaterialProperties GetWaterProperties()
		{
			MaterialProperties water;
			water.BaseColor = glm::vec4(0.012f, 0.03f, 0.032f, 1.0f);
			water.Roughness = 0.03f;
			water.IOR = 1.33f;
			water.Ripples = 0.2f;
			water.RippleSize = 2.0f;
			return water;
		}

		struct WaterMaterial
		{
			AssetHandle Asset = UUID::Null();
			std::string Path;
			bool Created = false;
		};

		// Materials/Water.stmat while it is as it was made, else the first free or unchanged "Water 2", "Water 3"...: lakes share a
		// material until one is changed. Null with the reason when none can be written.
		std::optional<WaterMaterial> FindOrCreateMaterial(EditorAssetManager& assets, std::string* outError)
		{
			const nlohmann::json document = Material::Create(GetWaterProperties())->Serialize();
			constexpr uint32_t c_MostMaterials = 1000;
			for (uint32_t number = 1; number <= c_MostMaterials; number++)
			{
				const std::string path = number == 1 ? std::string("Materials/Water.stmat") : fmt::format("Materials/Water {}.stmat", number);
				if (const std::optional<FoundAsset> found = FindAsset(path))
				{
					const Ref<Material> material = found->Type == AssetType::Material ? AssetManager::LoadAssetSync<Material>(found->Handle) : nullptr;
					if (material && material->Serialize() == document)
						return WaterMaterial { found->Handle, path, false };
					continue;
				}
				if (FileSystem::Exists(assets.GetAssetDirectory() / FileSystem::FromUTF8(path)))
					continue; // A file the registry does not list (yet): never written over
				const std::string text = JsonUtils::Dump(document, 1, '\t');
				const AssetHandle handle = assets.CreateNativeAsset(path, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()), outError);
				if (!handle.IsValid())
					return std::nullopt;
				return WaterMaterial { handle, path, true };
			}
			if (outError)
				*outError = fmt::format("Materials/ holds {} water materials that were changed: rename or remove some", c_MostMaterials);
			return std::nullopt;
		}

		// Nullopt while the plane's mesh loads, which the reflection is fitted to.
		std::optional<EditorCommandResult> PollWater(EditorContext& context, const WaterRequest& request)
		{
			const Ref<Scene> scene = request.EditScene.lock();
			if (!scene || scene != context.GetEditScene())
				return EditorCommandResult::Fail("The scene changed before the water was added; nothing was changed");
			if (context.IsPlaying())
				return EditorCommandResult::Fail("Play started before the water was added; nothing was changed (run it again once stopped)");
			std::string error;
			if (!context.CheckSceneEditable(&error))
				return EditorCommandResult::Fail(std::move(error));
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return EditorCommandResult::Fail("The project was closed before the water was added", EditorCommandError::Cancelled);
			const Entity parent = request.Parent.IsValid() ? scene->GetEntityByUUID(request.Parent) : Entity();
			if (request.Parent.IsValid() && !parent)
				return EditorCommandResult::Fail("The parent was deleted before the water was added; nothing was changed");
			if (!AssetManager::GetAsset<Mesh>(BuiltinAssets::PlaneMesh))
				return std::nullopt;
			// The parent's axes in the world: a parent's scale changes neither the lake's size nor its depth. One scaled to nothing has none.
			const glm::mat4 parentWorld = parent ? scene->GetWorldTransform(parent) : glm::mat4(1.0f);
			const auto getScale = [&parentWorld](int axis)
			{
				const float length = glm::length(glm::vec3(parentWorld[axis]));
				return std::isfinite(length) && length > c_SmallestScale ? length : 1.0f;
			};
			glm::vec3 translation = request.Translation.value_or(glm::vec3(0.0f));
			if (parent && !request.Translation && parent.HasComponent<MeshRendererComponent>())
			{
				// A mesh that is still to come is waited for, not one that is missing or cannot be read.
				const AssetHandle mesh = parent.GetComponent<MeshRendererComponent>().Mesh;
				bool pending = false;
				const AABB bounds = BoxResize::GetLocalBounds(*scene, parent, &pending);
				const AssetState state = assets->GetAssetState(mesh);
				if (pending && assets->IsHandleValid(mesh) && (state == AssetState::Unloaded || state == AssetState::Loading))
					return std::nullopt;
				if (bounds.IsValid())
					translation = glm::vec3(bounds.GetCenter().x, bounds.Max.y + c_Depth / getScale(1), bounds.GetCenter().z);
			}

			// The scene's part first, as only the material's file can fail then: what was made is rolled back and no material is left behind.
			const std::string full = fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities);
			if (scene->GetRegistryEntityCount() + 2 > Scene::c_MaxEntities)
				return EditorCommandResult::Fail(full);
			SceneEditTransaction transaction(*scene, fmt::format("Create {}", SceneEdit::QuoteName(request.Name)), {});
			Entity lake = parent ? scene->CreateChildEntity(parent, request.Name) : scene->CreateEntity(request.Name);
			if (!lake)
				return RollBackEdit(transaction, full, EditorCommandError::Failed);
			transaction.TrackCreated(lake.GetUUID());
			if (!request.Named && SceneEdit::MakeNameUnique(*scene, lake))
				transaction.SetName(fmt::format("Create {}", SceneEdit::QuoteName(lake.GetName())));
			TransformComponent& transform = lake.GetComponent<TransformComponent>();
			transform.Translation = translation;
			transform.Scale = glm::vec3(request.Size.x / getScale(0), 1.0f, request.Size.y / getScale(2));
			lake.MarkModified<TransformComponent>();
			Entity reflection = scene->CreateChildEntity(lake, "Planar Reflection");
			if (!reflection)
				return RollBackEdit(transaction, full, EditorCommandError::Failed);
			transaction.TrackCreated(reflection.GetUUID());
			const std::optional<WaterMaterial> material = FindOrCreateMaterial(*assets, &error);
			if (!material)
				return RollBackEdit(transaction, fmt::format("The water's material cannot be made: {}", error), EditorCommandError::Failed);
			MeshRendererComponent surface;
			surface.Mesh = BuiltinAssets::PlaneMesh;
			surface.Material = material->Asset;
			surface.CastShadows = false; // What is under water is lit through it
			lake.AddComponent<MeshRendererComponent>(surface);
			PlanarReflectionComponent mirror;
			mirror.MaxDistance = c_MirrorDistance;
			const PlanarReflectionComponent& component = reflection.AddComponent<PlanarReflectionComponent>(mirror);
			const glm::vec3 worldUp(scene->GetWorldTransform(lake)[1]);
			const float upLength = glm::length(worldUp);
			PlanarReflectionFit::FaceChoice up;
			up.Direction = upLength > 0.0f ? worldUp / upLength : glm::vec3(0.0f, 1.0f, 0.0f); // Under a parent scaled to nothing: any
			const PlanarReflectionFit::Result fit = PlanarReflectionFit::FitToSurface(*scene, lake, lake, up, component);
			PlanarReflectionFit::Fit whole; // The plane's own square, where what lies beside it still loads
			whole.Size = glm::vec2(1.0f);
			PlanarReflectionFit::Apply(reflection, fit.Face.value_or(whole));

			UndoStack& undo = context.GetUndoStack();
			uint64_t materialStep = 0;
			if (material->Created)
			{
				undo.Record(CreateScope<AssetCreateAction>(*assets, fmt::format("Create {}", material->Path), material->Asset, material->Path));
				materialStep = undo.GetLastRecordedSerial();
			}
			EditorCommandResult result = FinishEdit(context, transaction, { { "entity", UUIDToJson(lake.GetUUID()) }, { "reflection", UUIDToJson(reflection.GetUUID()) },
				{ "material", UUIDToJson(material->Asset) }, { "path", material->Path }, { "created", material->Created } });
			if (result.Success && materialStep != 0)
				undo.CombineLatest(materialStep, fmt::format("Create {}", SceneEdit::QuoteName(lake.GetName())));
			return result;
		}

	}

	void RegisterWaterCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "lighting.addWater",
			"Adds a lake (the Scene view's Shift+A > Water): a level plane of 20 x 20 m, or `size`, with a water material whose ripples run at the speed real "
			"water gives them, and a Planar Reflection fitted to it as its child, which moves and scales with it. Scale the lake to any size; its ripples keep "
			"theirs. The material is the project's Materials/Water.stmat while that is as it was made, else a new one (Water 2.stmat...), so changing one "
			"lake's water never changes another's: material.set {Ripples 0 to 1 (0.1 a pond, 0.2 a breeze, 0.5 a windy lake, 1 as steep as it goes), RippleSize (meters, the longest wave), "
			"RippleSpeed, RippleDirection (degrees about up from +X), BaseColor (what the depth looks like)}. Ripples move with the game's time: they rest in the edited scene and "
			"while paused (play.start shows them). Nothing collides with the water, and the bed and the shore are the scene's own: where ground lies at the "
			"water's height, raise the lake inside banks, or give the ground a hollow (a model with one). It shows from above alone. Water seen through (a pool's tiles) needs a transmissive material, which takes "
			"no planar reflection. Fails, changing nothing, without a project or while playing. One undo step for the entities and the material. "
			"Returns {entity, reflection, material, path, created (whether the material was made)}.",
			ObjectSchema({ { "translation", Vec3Schema("The middle of the surface, in world space, or under the parent in its space. Default: the origin, or "
				"under a parent with a mesh the middle of its top, 5 cm above it") },
				{ "size", { { "type", "array" }, { "items", { { "type", "number" }, { "exclusiveMinimum", 0 }, { "maximum", c_LargestSize } } }, { "minItems", 2 }, { "maxItems", 2 },
					{ "description", "Meters in the world along the lake's X and Z (default [20, 20]), whatever the parent's scale" } } },
				{ "parent", OptionalEntitySchema("Parent of the lake; null or omitted for the top level") },
				{ "name", StringSchema("The lake's name (default 'Water', numbered as copies are when the scene has one)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.addWater changes the edited scene");
				if (!context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open (project.open or project.create): water needs a material of the project");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				WaterRequest request;
				request.EditScene = scene;
				const Entity parent = arguments.FindEntity(*scene, "parent");
				request.Parent = parent ? parent.GetUUID() : UUID::Null();
				request.Named = parameters.contains("name");
				request.Name = arguments.GetString("name", "Water");
				if (arguments.Has("translation"))
				{
					if (const std::optional<glm::vec3> given = ReadVec3(parameters["translation"]))
						request.Translation = *given;
					else
						arguments.SetError("Parameter 'translation' must be three finite numbers");
				}
				if (arguments.Has("size"))
				{
					const nlohmann::json& size = parameters["size"];
					const bool numbers = size.is_array() && size.size() == 2 && size[0].is_number() && size[1].is_number();
					request.Size = numbers ? glm::vec2(size[0].get<float>(), size[1].get<float>()) : glm::vec2(0.0f);
					// Comparisons that a NaN fails
					if (!(request.Size.x > 0.0f && request.Size.y > 0.0f && request.Size.x <= c_LargestSize && request.Size.y <= c_LargestSize))
						arguments.SetError(fmt::format("Parameter 'size' must be two numbers above 0 and up to {} (meters along X and Z)", c_LargestSize));
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (std::optional<EditorCommandResult> result = PollWater(context, request))
					return std::move(*result);
				return EditorCommandResult::Defer([request = std::move(request)](EditorContext& pollContext) { return PollWater(pollContext, request); });
			} }));
	}

}
