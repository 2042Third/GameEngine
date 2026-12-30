#include <doctest/doctest.h>

#include "Audio/AudioTestUtils.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Asset/AssetImporter.h"
#include "Strata/Core/EngineServices.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/ProjectSettings.h"
#include "Strata/Core/SaveFiles.h"
#include "Strata/Core/SettingsRegistry.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Runtime/GameGraphicsService.h"
#include "Strata/Runtime/GameWindowService.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scripting/ScriptHostAPI.h"
#include "Strata/Scripting/ScriptValue.h"
#include "Strata/Scripting/ScriptingComponents.h"

#if ST_WITH_ANIMATION
	#include "Animation/GraphTestHarness.h"
	#include "Strata/Animation/AnimationClip.h"
	#include "Strata/Animation/AnimationClipSetup.h"
	#include "Strata/Animation/AnimationController.h"
	#include "Strata/Animation/AnimationGraphResources.h"
	#include "Strata/Animation/Graph/AnimationGraphData.h"
	#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
	#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
	#include "Strata/Animation/Graph/FootIKNode.h"
	#include "Strata/Animation/RootMotion.h"
	#include "Strata/Animation/Skeleton.h"
#endif
#if ST_WITH_VFX
	#include "Strata/VFX/ParticleModules.h"
	#include "Strata/VFX/ParticleSystemAsset.h"
#endif

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The property types script fields can have (derived from the engine's mapping, so new field types are included).
	std::set<PropertyType> GetScriptFieldTypes()
	{
		std::set<PropertyType> types;
		for (uint32_t valueType = 0; valueType < 256; valueType++)
		{
			if (const std::optional<PropertyType> type = ScriptFieldTypeToPropertyType(valueType))
				types.insert(*type);
		}
		return types;
	}

	std::string MissingAssetMessage(AssetType type)
	{
		return std::string("Asset type ") + AssetTypeToString(type) + ": add an asset of this type to StrataTests/FeatureTest/Assets";
	}

}

TEST_SUITE("FeatureTest")
{
	TEST_CASE("The feature project imports and loads without warnings")
	{
		LogCapture log;
		FeatureProject project;
		const Ref<EditorAssetManager>& manager = project.GetAssetManager();

		std::set<AssetType> types;
		for (const AssetMetadata& metadata : manager->GetAllMetadata())
		{
			if (metadata.IsBuiltin())
				continue;
			types.insert(metadata.Type);
			if (metadata.IsSubAsset())
				continue;

			INFO("Asset ", metadata.Path);
			const AssetImportInfo import = manager->GetImportInfo(metadata.Handle);
			CHECK(import.Imported);
			CHECK(import.Error.empty());
			for (const std::string& warning : import.Warnings)
				FAIL_CHECK("Import warning: ", warning);

			// The committed .meta files are exactly what the engine keeps: importing changed none of them.
			const std::filesystem::path metaPath = FileSystem::FromUTF8(metadata.Path + std::string(EditorAssetManager::c_MetaExtension));
			const std::optional<std::string> committed = FileSystem::ReadText(GetFeatureProjectSourceDirectory() / "Assets" / metaPath);
			REQUIRE(committed.has_value());
			CHECK(FileSystem::ReadText(project.GetProject()->GetAssetDirectory() / metaPath) == committed);

			// They hold every setting the importer writes for a new file: settings added later are written into them on
			// purpose, with their defaults, so they read like the .meta files the editor writes.
			const std::optional<nlohmann::json> meta = JsonUtils::Parse(*committed);
			REQUIRE(meta.has_value());
			const nlohmann::json* settings = JsonUtils::Find(*meta, "ImportSettings");
			const std::filesystem::path sourcePath = FileSystem::FromUTF8(metadata.Path);
			const AssetImporter* importer = AssetImporterRegistry::FindByExtension(FileSystem::ToUTF8(sourcePath.extension()));
			REQUIRE(importer);
			const nlohmann::json defaults = importer->GetDefaultSettings(sourcePath);
			for (const auto& [key, value] : defaults.items())
			{
				INFO("Import setting ", key);
				CHECK((settings && settings->contains(key)));
			}
		}

		// The project has an asset of every type (the types are found through their names, so new ones are included).
		for (uint16_t value = 1; std::string_view(AssetTypeToString(static_cast<AssetType>(value))) != "None"; value++)
		{
			INFO(MissingAssetMessage(static_cast<AssetType>(value)));
			CHECK(types.contains(static_cast<AssetType>(value)));
		}

		LoadAllAssets(*manager);
		for (const LogEntry& entry : log.GetEntries())
		{
			if (entry.Level >= LogLevel::Warn)
				FAIL_CHECK("Unexpected ", std::string(LogLevelToString(entry.Level)), " from ", entry.Logger, ": ", entry.Message);
		}

		// The textures cook to the formats their usage gives with default settings: block-compressed color, normal map and
		// one-channel (grayscale) data, half-float HDR.
		const std::pair<std::string, TextureFormat> textures[] = { { "Textures/Checker.png", TextureFormat::BC7SRGB },
			{ "Textures/Bumps_normal.png", TextureFormat::BC5 }, { "Textures/Roughness.png", TextureFormat::BC4 }, { "Textures/Packed_mask.png", TextureFormat::BC7 },
			{ "Textures/Sky.hdr", TextureFormat::RGBA16F } };
		for (const auto& [path, format] : textures)
		{
			INFO("Texture ", path);
			const Ref<Texture> texture = std::dynamic_pointer_cast<Texture>(manager->LoadAssetSync(manager->FindAssetByPath(path)));
			REQUIRE(texture);
			CHECK(texture->GetSpecification().Format == format);
			CHECK(texture->GetSpecification().Grayscale == (format == TextureFormat::BC4));
		}

		// The materials read separate maps with their channels and a specular level; the light panel's document is version 1,
		// as older projects have them, whose packed map reads as the roughness and metallic maps. The others are written as
		// the engine writes them (every property: a property added later is written into them on purpose).
		const AssetHandle mask = manager->FindAssetByPath("Textures/Packed_mask.png");
		REQUIRE(mask.IsValid());
		const Ref<Material> ground = std::dynamic_pointer_cast<Material>(manager->LoadAssetSync(manager->FindAssetByPath("Materials/Feature.stmat")));
		REQUIRE(ground);
		CHECK(ground->GetProperties().RoughnessMap == manager->FindAssetByPath("Textures/Roughness.png"));
		CHECK(ground->GetProperties().MetallicMap == mask);
		CHECK(ground->GetProperties().MetallicChannel == MaterialChannel::R);
		CHECK(ground->GetProperties().OcclusionMap == mask);
		CHECK(ground->GetProperties().OcclusionChannel == MaterialChannel::G);
		CHECK(ground->GetProperties().Specular == 0.8f);
		// The ground tiles over its mesh's coordinates; the box-projected copies lay the same textures half a tile per meter, in the
		// wall's own axes (with a normal map) and in the world's (the step and the block beside it continue one pattern).
		CHECK(ground->GetProperties().UVProjection == MaterialUVProjection::Mesh);
		CHECK(ground->GetProperties().UVTiling == glm::vec2(10.0f));
		for (const auto& [path, projection] : { std::pair<const char*, MaterialUVProjection> { "Materials/FeatureBoxObject.stmat", MaterialUVProjection::BoxObject },
			{ "Materials/FeatureBoxWorld.stmat", MaterialUVProjection::BoxWorld } })
		{
			INFO("Material ", path);
			const Ref<Material> box = std::dynamic_pointer_cast<Material>(manager->LoadAssetSync(manager->FindAssetByPath(path)));
			REQUIRE(box);
			CHECK(box->GetProperties().UVProjection == projection);
			CHECK(box->GetProperties().UVTiling == glm::vec2(0.5f));
			CHECK(box->GetProperties().NormalMap == ground->GetProperties().NormalMap);
		}
		// The water in the mirror.
		const Ref<Material> water = std::dynamic_pointer_cast<Material>(manager->LoadAssetSync(manager->FindAssetByPath("Materials/FeatureWater.stmat")));
		REQUIRE(water);
		CHECK(water->GetProperties().Ripples == 0.3f);
		CHECK(water->GetProperties().RippleSize == 0.5f);
		CHECK(water->GetProperties().RippleSpeed == 1.5f);
		CHECK(water->GetProperties().RippleDirection == 30.0f);
		const Ref<Material> panel = std::dynamic_pointer_cast<Material>(manager->LoadAssetSync(manager->FindAssetByPath("Materials/FeatureLightPanel.stmat")));
		REQUIRE(panel);
		CHECK(panel->GetProperties().RoughnessMap == mask);
		CHECK(panel->GetProperties().MetallicMap == mask);
		CHECK(panel->GetProperties().RoughnessChannel == MaterialChannel::G);
		CHECK(panel->GetProperties().MetallicChannel == MaterialChannel::B);
		// The same values (the engine writes floats in their shortest form: 1 for 1.0, 0.7 for 0.7f).
		std::function<bool(const nlohmann::json&, const nlohmann::json&)> sameDocument = [&](const nlohmann::json& a, const nlohmann::json& b)
		{
			if (a.is_number() && b.is_number())
				return std::abs(a.get<double>() - b.get<double>()) <= 1e-6;
			if (a.type() != b.type() || a.size() != b.size())
				return false;
			if (a.is_object())
				return std::all_of(a.items().begin(), a.items().end(), [&](const auto& item) { return b.contains(item.key()) && sameDocument(item.value(), b[item.key()]); });
			if (a.is_array())
			{
				for (size_t index = 0; index < a.size(); index++)
				{
					if (!sameDocument(a[index], b[index]))
						return false;
				}
				return true;
			}
			return a == b;
		};
		for (const AssetMetadata& metadata : manager->GetAllMetadata())
		{
			if (metadata.Type != AssetType::Material || metadata.IsBuiltin() || metadata.IsSubAsset() || metadata.Path == "Materials/FeatureLightPanel.stmat")
				continue;
			INFO("Material ", metadata.Path);
			const std::optional<std::string> committed = FileSystem::ReadText(GetFeatureProjectSourceDirectory() / "Assets" / FileSystem::FromUTF8(metadata.Path));
			REQUIRE(committed.has_value());
			const std::optional<nlohmann::json> document = JsonUtils::Parse(*committed);
			REQUIRE(document.has_value());
			const Ref<Material> material = std::dynamic_pointer_cast<Material>(manager->LoadAssetSync(metadata.Handle));
			REQUIRE(material);
			INFO("Written by the engine: ", JsonUtils::Dump(material->Serialize(), 1, '\t'));
			CHECK(sameDocument(*document, material->Serialize()));
		}

		// The platform's import leaves out the node its .meta's Exclude Nodes names, and takes the specular level of its
		// KHR_materials_specular.
		const AssetHandle platform = manager->FindAssetByPath("Models/Platform.gltf");
		const Ref<Model> model = std::dynamic_pointer_cast<Model>(manager->LoadAssetSync(platform));
		REQUIRE(model);
		Scene scene;
		const std::vector<Entity> roots = model->Instantiate(scene);
		std::set<std::string> names;
		for (const Entity root : roots)
		{
			std::vector<Entity> stack = { root };
			while (!stack.empty())
			{
				const Entity entity = stack.back();
				stack.pop_back();
				names.insert(entity.GetName());
				for (const Entity child : entity.GetChildren())
					stack.push_back(child);
			}
		}
		CHECK(names.contains("Beacon"));
		CHECK_FALSE(names.contains("LeftOut"));
		bool specularLevel = false;
		for (const AssetMetadata& metadata : manager->GetAllMetadata())
		{
			if (metadata.Type != AssetType::Material || metadata.Parent != platform)
				continue;
			const Ref<Material> material = std::dynamic_pointer_cast<Material>(manager->LoadAssetSync(metadata.Handle));
			specularLevel = specularLevel || (material && material->GetProperties().Specular == 0.5f);
		}
		CHECK(specularLevel);
	}

#if ST_WITH_ANIMATION
	TEST_CASE("Every registered animation graph node type runs in a graph of the feature project")
	{
		LogCapture log;
		FeatureProject project;
		const Ref<EditorAssetManager>& manager = project.GetAssetManager();
		const std::vector<AssetMetadata> skeletons = manager->GetAllMetadata(AssetType::Skeleton);
		REQUIRE_FALSE(skeletons.empty());
		const Ref<const Skeleton> skeleton = std::dynamic_pointer_cast<Skeleton>(manager->LoadAssetSync(skeletons[0].Handle));
		REQUIRE(skeleton);
		const RootMotionSetup rootMotion = RootMotionSetup::Create(*skeleton);

		// The node types the documents name, and those that ran (were updated or read in an update).
		std::set<std::string> named;
		std::set<std::string> ran;
		uint32_t graphs = 0;
		for (const AssetMetadata& metadata : manager->GetAllMetadata(AssetType::AnimationController))
		{
			INFO("Controller ", metadata.Path);
			const Ref<AnimationController> controller = std::dynamic_pointer_cast<AnimationController>(manager->LoadAssetSync(metadata.Handle));
			REQUIRE(controller);
			if (!controller->IsGraph())
				continue;
			graphs++;
			CHECK(controller->GetGraphProblem().empty());
			REQUIRE(controller->GetGraph());
			const AnimationGraphDefinition& definition = *controller->GetGraph();
			for (const AnimationFlowGraph& graph : controller->GetGraphData()->Graphs)
			{
				for (const AnimationGraphNode& node : graph.Nodes)
					named.insert(node.Type);
			}
			// It runs on the project's skeleton without a scene, as an animator applying root motion will run it, with the
			// assets its nodes name as the Animation system resolves them (clip setups bound to their clips).
			std::vector<Ref<Asset>> resources;
			const AnimationNodeRegistry& registry = controller->GetRegistry() ? *controller->GetRegistry() : AnimationNodeRegistry::GetProcessRegistry();
			for (const AnimationGraphResource& resource : controller->GetGraph()->GetResources())
			{
				const Ref<Asset> asset = manager->LoadAssetSync(resource.Handle);
				if (const Ref<AnimationClipSetup> setup = std::dynamic_pointer_cast<AnimationClipSetup>(asset))
					CHECK(manager->LoadAssetSync(setup->GetClip()));
				AnimationGraphResolvedResource resolved = AnimationGraphResources::Resolve(manager.get(), registry, resource);
				CHECK(resolved.State == AnimationGraphResourceState::Ready);
				resources.push_back(std::move(resolved.LoadedAsset));
			}
			GraphTestHarness harness(controller->GetGraph(), skeleton, resources);
			// Every node can do its work (a Clip node plays its clip).
			for (const AnimationGraphNodeProblem& problem : harness.GetInstance().GetProblems())
				FAIL_CHECK("Node ", definition.GetNode(problem.Node).Path, ": ", problem.Message);
			harness.GetInstance().SetRootMotion(&rootMotion);
			const int32_t swing = harness.GetInstance().FindParameter("Swing");
			for (int update = 0; update < 30; update++)
			{
				harness.Update(1.0f / 30.0f);
				for (const GraphNodeIndex node : harness.GetInstance().GetActiveNodes())
					ran.insert(definition.GetNode(node).Descriptor->Name);
				// Its Raised and Swing parameters reverse and restart the clip: the Swing trigger restarts it once, in the
				// next update, which consumes it.
				if (update == 10 && swing >= 0)
					harness.SetBool("Swing", true);
				// ArmBlends' Hold and Stance switch its bone masks, which blend to the new ones.
				if (update == 15 && harness.GetInstance().FindParameter("Hold") >= 0)
					harness.SetBool("Hold", true);
				if (update == 15 && harness.GetInstance().FindParameter("Stance") >= 0)
					harness.SetID("Stance", "Tense");
			}
			if (swing >= 0)
				CHECK_FALSE(harness.GetInstance().GetParameters()[static_cast<size_t>(swing)].Bool);
			for (const JointPose& joint : harness.GetPose())
				CHECK((std::isfinite(joint.Translation.x) && std::isfinite(joint.Rotation.w) && std::isfinite(joint.Scale.y)));
		}
		CHECK(graphs > 0);
		for (const AnimationNodeDescriptor* descriptor : AnimationNodeRegistry::GetProcessRegistry().GetAll())
		{
			INFO("Animation graph node type ", descriptor->Name, ": use it where it runs in a version 2 controller (.stanimator) of StrataTests/FeatureTest/Assets");
			CHECK(named.contains(descriptor->Name));
			// Every type runs: poses, layers and masks, and the values, conditions and parameters something reads.
			CHECK(ran.contains(descriptor->Name));
		}
		for (const LogEntry& entry : log.GetEntries())
		{
			if (entry.Level >= LogLevel::Warn)
				FAIL_CHECK("Unexpected ", std::string(LogLevelToString(entry.Level)), " from ", entry.Logger, ": ", entry.Message);
		}
	}

	TEST_CASE("The feature arm's IK control is grounded by FootIK through the knee it names")
	{
		// ArmGrip.stanimator: FootIK whose feet are the arm's Grip joint (an IK control under the shoulder, where the wrist
		// rests) and whose knees are the elbow. Ground 0.3 m below the character with the pelvis (the shoulder) dropping 0.2 m
		// at most: the control goes onto the ground, the forearm ending at it with its length.
		FeatureProject project;
		const Ref<EditorAssetManager>& manager = project.GetAssetManager();
		const Ref<const Skeleton> skeleton = std::dynamic_pointer_cast<Skeleton>(manager->LoadAssetSync(manager->GetAllMetadata(AssetType::Skeleton).at(0).Handle));
		REQUIRE(skeleton);
		const Ref<AnimationController> controller = std::dynamic_pointer_cast<AnimationController>(manager->LoadAssetSync(manager->FindAssetByPath("Animations/ArmGrip.stanimator")));
		REQUIRE(controller);
		REQUIRE(controller->GetGraph());
		GraphTestHarness harness(controller->GetGraph(), skeleton, {});
		for (uint32_t probe = 0; probe < 2; probe++)
		{
			GraphProbeResult ground;
			ground.Hit = true;
			ground.Position = glm::vec3(0.0f, -0.3f, 0.0f);
			ground.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
			harness.SetProbeResult(probe, ground);
		}
		harness.Update(1.0f / 30.0f);
		// One under each foot, and (GapWidth) those around them, which found nothing here.
		REQUIRE(harness.GetInstance().GetProbeRequests().size() == 2 + 2 * FootIKTask::c_GapProbes);
		std::vector<glm::mat4> model(skeleton->GetJointCount());
		skeleton->ComputeModelTransforms(harness.GetPose(), model);
		auto position = [&](const char* joint) { return glm::vec3(model[skeleton->FindJoint(joint)][3]); };
		CHECK(position("Shoulder").y == doctest::Approx(-0.2f).epsilon(1.0e-4));
		CHECK(glm::distance(position("Grip"), glm::vec3(0.0f, 0.7f, 0.0f)) < 1.0e-4f);
		CHECK(glm::distance(position("Elbow"), position("Grip")) == doctest::Approx(0.5f).epsilon(1.0e-4));
		CHECK(glm::distance(position("Shoulder"), position("Elbow")) == doctest::Approx(0.5f).epsilon(1.0e-4));

		// Walls that face each other on both sides, near enough: a gap in the ground, which the control passes over.
		for (uint32_t probe = 2; probe < 2 + 2 * FootIKTask::c_GapProbes; probe++)
		{
			GraphProbeResult wall;
			wall.Hit = true;
			wall.Normal = glm::vec3(probe % 2 == 0 ? -1.0f : 1.0f, 0.0f, 0.0f);
			wall.Distance = 0.15f;
			harness.SetProbeResult(probe, wall);
		}
		harness.Update(1.0f);
		skeleton->ComputeModelTransforms(harness.GetPose(), model);
		CHECK(glm::distance(position("Grip"), glm::vec3(0.0f, 1.0f, 0.0f)) < 1.0e-4f);
	}

	TEST_CASE("The clip kept beside the feature arm comes with it, the mirror image of the one it is made from")
	{
		FeatureProject project;
		const Ref<EditorAssetManager>& manager = project.GetAssetManager();
		const AssetHandle arm = manager->FindAssetByPath("Models/Arm.gltf");
		REQUIRE(arm.IsValid());
		const Ref<AnimationClip> wave = AssetManager::LoadAssetSync<AnimationClip>(DeriveSubAssetHandle(arm, "Animation/Wave"));
		const Ref<AnimationClip> left = AssetManager::LoadAssetSync<AnimationClip>(DeriveSubAssetHandle(arm, "Animation/Wave Left"));
		const Ref<Skeleton> skeleton = AssetManager::LoadAssetSync<Skeleton>(DeriveSubAssetHandle(arm, "Skeleton"));
		REQUIRE(wave);
		REQUIRE(left);
		REQUIRE(skeleton);
		CHECK(left->GetName() == "Wave Left");
		CHECK(left->GetDuration() == wave->GetDuration());
		const auto getWrist = [&](const AnimationClip& clip)
		{
			std::vector<JointPose> pose = skeleton->GetRestPose();
			clip.Sample(clip.Bind(*skeleton), 0.5f, pose);
			std::vector<glm::mat4> model(pose.size());
			skeleton->ComputeModelTransforms(pose, model);
			return glm::vec3(model[skeleton->FindJoint("Wrist")][3]);
		};
		const glm::vec3 right = getWrist(*wave);
		const glm::vec3 mirrored = getWrist(*left);
		CHECK(std::abs(right.x) > 0.5f);
		CHECK(glm::length(mirrored - glm::vec3(-right.x, right.y, right.z)) < 0.01f);
	}

#endif

#if ST_WITH_VFX
	TEST_CASE("Every registered particle module and every value kind is used by an effect of the feature project")
	{
		LogCapture log;
		FeatureProject project;
		const Ref<EditorAssetManager>& manager = project.GetAssetManager();
		std::set<std::string> modules;
		std::set<ParticleValueMode> valueModes;
		std::set<ParticleColorMode> colorModes;
		uint32_t effects = 0;
		for (const AssetMetadata& metadata : manager->GetAllMetadata(AssetType::ParticleSystem))
		{
			INFO("Effect ", metadata.Path);
			const Ref<ParticleSystemAsset> effect = std::dynamic_pointer_cast<ParticleSystemAsset>(manager->LoadAssetSync(metadata.Handle));
			REQUIRE(effect);
			CHECK(effect->GetWarnings().empty());
			effects++;
			for (const ParticleEmitterData& emitter : effect->GetData().Emitters)
			{
				std::vector<const ParticleModuleData*> all = { &emitter.Simulation, &emitter.Renderer };
				for (const ParticleModuleData& module : emitter.Modules)
					all.push_back(&module);
				for (const ParticleModuleData* module : all)
				{
					const ParticleModuleDescriptor* descriptor = ParticleModuleRegistry::GetProcessRegistry().Find(module->Type);
					REQUIRE(descriptor);
					if (module->Enabled)
						modules.insert(module->Type);
					for (size_t field = 0; field < descriptor->Fields.size() && field < module->Fields.size(); field++)
					{
						if (const ParticleValue* value = std::get_if<ParticleValue>(&module->Fields[field]))
							valueModes.insert(value->Mode);
						if (const ParticleColorValue* color = std::get_if<ParticleColorValue>(&module->Fields[field]))
						{
							colorModes.insert(color->Mode);
							if (color->Mode == ParticleColorMode::Temperature)
								valueModes.insert(color->Temperature.Mode);
						}
					}
				}
			}
		}
		CHECK(effects > 0);
		for (const ParticleModuleDescriptor* descriptor : ParticleModuleRegistry::GetProcessRegistry().GetAll())
		{
			INFO("Particle module ", descriptor->Type, ": use it, enabled, in an effect (.stparticles) of StrataTests/FeatureTest/Assets");
			CHECK(modules.contains(descriptor->Type));
		}
		for (ParticleValueMode mode : { ParticleValueMode::Constant, ParticleValueMode::Range, ParticleValueMode::Curve, ParticleValueMode::CurveRange })
			CHECK(valueModes.contains(mode));
		for (ParticleColorMode mode : { ParticleColorMode::Color, ParticleColorMode::Gradient, ParticleColorMode::RandomFromGradient, ParticleColorMode::Temperature })
			CHECK(colorModes.contains(mode));
		for (const LogEntry& entry : log.GetEntries())
		{
			if (entry.Level >= LogLevel::Warn)
				FAIL_CHECK("Unexpected ", std::string(LogLevelToString(entry.Level)), " from ", entry.Logger, ": ", entry.Message);
		}
	}
#endif

	TEST_CASE("Every registered project section is set in FeatureTest.stproj with a non-default value")
	{
		FeatureProject project;
		const ProjectSettingsValues& values = project.GetProject()->GetSettings();
		size_t sections = 0;
		for (const SettingsSection& section : SettingsRegistry::GetProcessRegistry().GetAll())
		{
			if (section.Scope != SettingsScope::Project)
				continue;
			CAPTURE(section.Id);
			sections++;
			// Stored, valid (provided) and not the default: the project exercises what the section can say.
			const nlohmann::json* value = values.FindSection(section.Id);
			REQUIRE(value != nullptr);
			CHECK(*value != section.GetDefault());
			CHECK(EngineServices::Get<IProjectSettings>()->FindSection(section.Id) == value);
		}
		CHECK(sections > 0);
	}

	TEST_CASE("The feature scene contains every component with non-default values")
	{
		FeatureProject project;
		const Ref<Scene> scene = project.LoadStartScene();
		entt::registry& registry = scene->GetRegistry();
		const std::vector<Entity> entities = scene->GetEntitiesInHierarchyOrder();

		for (const ComponentInfo* info : ComponentRegistry::GetAll())
		{
			INFO("Component ", info->Name, ": the feature scene (StrataTests/FeatureTest/Assets/Scenes/Feature.stscene) must contain it, and "
				"every property must have a non-default value on at least one entity");

			// A default-constructed instance to compare with.
			entt::registry defaults;
			const entt::entity defaultEntity = defaults.create();
			const void* defaultComponent = info->Add(defaults, defaultEntity);

			std::vector<entt::entity> owners;
			for (const Entity entity : entities)
			{
				if (info->Has(registry, entity.GetHandle()))
					owners.push_back(entity.GetHandle());
			}
			CHECK_FALSE(owners.empty());

			for (const PropertyInfo& property : info->Properties)
			{
				INFO("Property ", property.Name);
				const PropertyValue defaultValue = property.GetValue(defaultComponent);
				bool nonDefault = false;
				for (const entt::entity owner : owners)
				{
					const PropertyValue value = property.GetValue(info->Get(registry, owner));
					nonDefault |= value != defaultValue;

					// References resolve: assets are registered, entities exist.
					if (property.Type == PropertyType::Asset && std::get<UUID>(value).IsValid())
						CHECK(project.GetAssetManager()->IsHandleValid(std::get<UUID>(value)));
					if (property.Type == PropertyType::Entity && std::get<UUID>(value).IsValid())
						CHECK(scene->GetEntityByUUID(std::get<UUID>(value)).IsValid());
				}
				CHECK(nonDefault);
			}
		}
	}

	TEST_CASE("The feature scene overrides script fields of every type")
	{
		FeatureProject project;
		const Ref<Scene> scene = project.LoadStartScene();

		std::set<PropertyType> overridden;
		for (const Entity entity : scene->GetEntitiesInHierarchyOrder())
		{
			const ScriptComponent* scripts = entity.TryGetComponent<ScriptComponent>();
			if (!scripts)
				continue;
			for (const ScriptEntry& entry : scripts->Scripts)
			{
				for (const ScriptFieldValue& field : entry.Fields)
				{
					overridden.insert(field.Type);
					if (field.Type == PropertyType::Asset && std::get<UUID>(field.Value).IsValid())
						CHECK(project.GetAssetManager()->IsHandleValid(std::get<UUID>(field.Value)));
					if (field.Type == PropertyType::Entity && std::get<UUID>(field.Value).IsValid())
						CHECK(scene->GetEntityByUUID(std::get<UUID>(field.Value)).IsValid());
				}
			}
		}

		for (const PropertyType type : GetScriptFieldTypes())
		{
			INFO("Script field type ", PropertyTypeToString(type), ": override a field of this type in the feature scene");
			CHECK(overridden.contains(type));
		}
	}

	TEST_CASE("The feature scene plays headless with every script check passing")
	{
		// Audio without an output device, as headless games have it, so that the scripts' sounds play.
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		FeatureProject project;
		LoadAllAssets(*project.GetAssetManager());
		const Ref<Scene> scene = project.LoadStartScene();
		ScopedScriptEngine engine(GetFeatureScriptModule());
		// The game's shell as a headless game has it: a window service without a window, and saves in a directory of its own.
		GameWindowService window(nullptr);
		EngineServices::ScopedProvider<IGameWindow> windowProvider(window);
		SaveDirectory saves(CreateTemporaryDirectory("FeatureSaves"));
		EngineServices::ScopedProvider<IGameSaves> savesProvider(saves);
		// Its title, the feature project's (FeatureTest.stproj).
		struct FeatureTitle final : IGameTitle
		{
			std::string GetTitle() override { return "Strata Feature Test"; }
		};
		FeatureTitle title;
		EngineServices::ScopedProvider<IGameTitle> titleProvider(title);
		// Its graphics options over the project's quality, kept in the same directory.
		GameGraphicsService graphics(EngineServices::Get<IProjectSettings>(), &saves);
		EngineServices::ScopedProvider<IGameGraphics> graphicsProvider(graphics);

		ScopedScriptLogLevel scriptLogLevel;
		LogCapture log;
		ResetScriptHostCallCounts();

		// Drawn between fixed steps, as games are (the feature scripts check what they see of it).
		scene->SetInterpolation(true);
		scene->OnRuntimeStart();
		const auto advanceFrame = [&]()
		{
			project.GetAssetManager()->Update();
			scene->OnUpdateRuntime(c_FeatureFrameTime);
		};
		PlayFeatureScene(*scene, *engine, advanceFrame);
		CHECK(engine->GetLoadCount() == 2);
		CheckFeatureResults(*scene, *engine);

		// The game asks to quit after the scenario; headless, nobody acts on it, so the scene keeps the requests (the quit,
		// and the restart that replaced the earlier loads).
		const int32_t exitCode = PlayFeatureQuitFrame(*scene, *engine, advanceFrame);
		CHECK(scene->GetQuitRequest() == exitCode);
		CHECK(scene->GetSceneLoadRequest() == UUID::Null());
		CHECK(GetField<std::string>(GetScriptSystem(*scene), scene->FindEntityByName("Game Features"), "GameFeatures", "Failure").empty());

		// Every host function of the script API was called.
		for (const ScriptHostFunctionCalls& function : GetScriptHostCallCounts())
		{
			INFO("Host function ", std::string(function.Name), " was never called: exercise it in a feature script (StrataTests/FeatureTest/Scripts)");
			CHECK(function.Calls > 0);
		}

		// Stopping destroys every instance (OnDestroy is journaled).
		scene->OnRuntimeStop();
		CheckFeatureJournal(*scene, *engine);
		CheckFeatureLog(log.GetEntries());
	}
}
