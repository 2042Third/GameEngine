#include "UI/ComponentDrawers.h"

#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/Icons.h"
#include "UI/PropertyWidgets.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Physics/PhysicsJointComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/VFXComponents.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>

namespace Strata::UI
{

	namespace
	{

		// The physics joints' components (Physics/PhysicsJointComponents.h), which share their drawers.
		std::array<entt::id_type, 7> GetJointComponentTypes()
		{
			return { entt::type_id<FixedJointComponent>().hash(), entt::type_id<HingeJointComponent>().hash(), entt::type_id<SliderJointComponent>().hash(),
				entt::type_id<BallJointComponent>().hash(), entt::type_id<DistanceJointComponent>().hash(), entt::type_id<WheelJointComponent>().hash(),
				entt::type_id<MotorJointComponent>().hash() };
		}

		std::unordered_map<entt::id_type, ComponentDrawer> MakeBuiltinDrawers()
		{
			std::unordered_map<entt::id_type, ComponentDrawer> drawers;
			drawers[entt::type_id<UIRectComponent>().hash()] = &DrawUIRect;
			for (const entt::id_type joint : GetJointComponentTypes())
				drawers[joint] = &DrawPhysicsJoint;
			drawers[entt::type_id<RigidBodyComponent>().hash()] = &DrawRigidBody;
			return drawers;
		}

		std::unordered_map<entt::id_type, ComponentDrawer>& GetDrawers()
		{
			static std::unordered_map<entt::id_type, ComponentDrawer> s_Drawers = MakeBuiltinDrawers();
			return s_Drawers;
		}

		// By component type, then property name (looked up by string_view: the Inspector asks for every row it draws).
		using PropertyDrawerMap = std::unordered_map<entt::id_type, std::map<std::string, PropertyDrawer, std::less<>>>;

		PropertyDrawerMap MakeBuiltinPropertyDrawers()
		{
			PropertyDrawerMap drawers;
			drawers[entt::type_id<PostProcessComponent>().hash()]["TAAPreset"] = &DrawTemporalAntiAliasingPreset;
			drawers[entt::type_id<AttachToJointComponent>().hash()]["Joint"] = &DrawAttachedJoint;
			for (const entt::id_type joint : GetJointComponentTypes())
			{
				drawers[joint]["BodyA"] = &DrawJointBody;
				drawers[joint]["BodyB"] = &DrawJointBody;
			}
			drawers[entt::type_id<ParticleSystemComponent>().hash()]["Effect"] = &DrawParticleEffect;
			return drawers;
		}

		PropertyDrawerMap& GetPropertyDrawers()
		{
			static PropertyDrawerMap s_Drawers = MakeBuiltinPropertyDrawers();
			return s_Drawers;
		}

		// The TAA's tunables, as the registry names them (PostProcessComponent), with the condition under which a start writes
		// them: ClipWidth only for tight clipping and the threshold only with rejection, as SetTemporalAntiAliasingSettings does.
		struct TemporalTunable
		{
			const char* Property;
			bool (*Written)(const TemporalAntiAliasingSettings& settings);
		};

		constexpr TemporalTunable c_TemporalTunables[] = {
			{ "TAAHistoryFrames", nullptr },
			{ "TAAMotionResponse", nullptr },
			{ "TAAMaxMotionWeight", nullptr },
			{ "TAAResampleWeight", nullptr },
			{ "TAAHistoryClamp", nullptr },
			{ "TAAClipWidth", [](const TemporalAntiAliasingSettings& settings) { return settings.HistoryClamp == TemporalHistoryClamp::Variance; } },
			{ "TAATransparentWeight", nullptr },
			{ "TAADisocclusionRejection", nullptr },
			{ "TAADisocclusionThreshold", [](const TemporalAntiAliasingSettings& settings) { return settings.DisocclusionRejection; } },
			{ "TAASharpening", nullptr },
		};

		// The values component.set writes for the choice of `preset`: the preset, and for Custom the start every selected entity
		// shares (none when they differ).
		nlohmann::json GetTemporalAntiAliasingPresetValues(std::span<const Entity> entities, const ComponentInfo& info, const PropertyInfo& presetProperty,
			TemporalAntiAliasingPreset preset)
		{
			nlohmann::json values = nlohmann::json::object();
			values[presetProperty.Name] = PropertyValueToJson(presetProperty, PropertyValue(static_cast<int32_t>(preset)));
			if (preset != TemporalAntiAliasingPreset::Custom)
				return values;
			std::optional<TemporalAntiAliasingSettings> start;
			for (const Entity entity : entities)
			{
				const TemporalAntiAliasingSettings entityStart = GetTemporalAntiAliasingCustomStart(entity.GetComponent<PostProcessComponent>());
				if (start && *start != entityStart)
					return values;
				start = entityStart;
			}
			if (!start)
				return values;
			PostProcessComponent copy = entities.front().GetComponent<PostProcessComponent>();
			SetTemporalAntiAliasingSettings(copy, *start);
			for (const TemporalTunable& tunable : c_TemporalTunables)
			{
				const PropertyInfo* property = info.FindProperty(tunable.Property);
				if (property && (!tunable.Written || tunable.Written(*start)))
					values[property->Name] = PropertyValueToJson(*property, property->GetValue(&copy));
			}
			return values;
		}

		nlohmann::json EntitiesToJson(std::span<const Entity> entities)
		{
			nlohmann::json ids = nlohmann::json::array();
			for (const Entity entity : entities)
				ids.push_back(UUIDToJson(entity.GetUUID()));
			return ids;
		}

	}

	void PropertyDrawers::Register(entt::id_type type, std::string_view property, PropertyDrawer drawer)
	{
		GetPropertyDrawers()[type][std::string(property)] = std::move(drawer);
	}

	const PropertyDrawer* PropertyDrawers::Find(entt::id_type type, std::string_view property)
	{
		const PropertyDrawerMap& drawers = GetPropertyDrawers();
		const auto component = drawers.find(type);
		if (component == drawers.end())
			return nullptr;
		const auto it = component->second.find(property);
		return it == component->second.end() ? nullptr : &it->second;
	}

	bool DrawTemporalAntiAliasingPreset(EditorContext& context, const PropertyDrawContext& row)
	{
		if (row.Entities.empty())
			return true;
		PropertyWidgetOptions options;
		options.Mixed = row.Mixed;
		options.ProbeKey = row.ProbeKey;
		PropertyValue value = row.Value;
		ImGui::BeginDisabled(row.Disabled);
		const PropertyEditResult result = DrawPropertyWidget(row.Property, value, *row.Entities.front().GetScene(), options);
		ImGui::EndDisabled();
		if (!result.Changed || !std::holds_alternative<int32_t>(value))
			return true;
		const auto preset = static_cast<TemporalAntiAliasingPreset>(std::get<int32_t>(value));
		RunEditorCommand(context, row.Commands, "component.set", { { "entities", EntitiesToJson(row.Entities) }, { "component", row.Info.Name },
			{ "values", GetTemporalAntiAliasingPresetValues(row.Entities, row.Info, row.Property, preset) } });
		return true;
	}

	bool DrawAttachedJoint(EditorContext& context, const PropertyDrawContext& row)
	{
		const std::string* joint = std::get_if<std::string>(&row.Value);
		if (row.Entities.empty() || row.Mixed || row.Disabled || !joint)
			return false;
		// The animator every selected entity attaches to, and its skeleton.
		const UUID animatorId = row.Entities.front().GetComponent<AttachToJointComponent>().Animator;
		for (const Entity& entity : row.Entities)
		{
			if (entity.GetComponent<AttachToJointComponent>().Animator != animatorId)
				return false;
		}
		Scene& scene = *row.Entities.front().GetScene();
		const Entity animator = animatorId.IsValid() ? scene.GetEntityByUUID(animatorId) : Entity();
		AssetManagerBase* assets = scene.GetAssetManager();
		if (!animator || !animator.HasComponent<AnimatorComponent>() || !assets)
			return false;
		const Ref<Skeleton> skeleton = assets->GetAsset<Skeleton>(animator.GetComponent<AnimatorComponent>().Skeleton);
		if (!skeleton)
			return false;
		std::string chosen;
		if (NameCombo(std::string(row.ProbeKey).c_str(), *joint, skeleton->GetJointNames(), chosen, true,
			"Not a joint of the animator's skeleton: the entity stays where it is until the joint exists"))
		{
			RunEditorCommand(context, row.Commands, "component.set", { { "entities", EntitiesToJson(row.Entities) }, { "component", row.Info.Name },
				{ "values", { { row.Property.Name, chosen } } } });
		}
		return true;
	}

	bool DrawParticleEffect(EditorContext& context, const PropertyDrawContext& row)
	{
		const UUID* effect = std::get_if<UUID>(&row.Value);
		if (row.Entities.empty() || !effect)
			return false;
		Scene& scene = *row.Entities.front().GetScene();
		const ImGuiStyle& style = ImGui::GetStyle();
		PropertyWidgetOptions options;
		options.Mixed = row.Mixed;
		options.ProbeKey = row.ProbeKey;
		options.TrailingWidth = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
		PropertyValue value = row.Value;
		ImGui::BeginDisabled(row.Disabled);
		const PropertyEditResult result = DrawPropertyWidget(row.Property, value, scene, options);
		ImGui::EndDisabled();
		if (result.Changed)
		{
			RunEditorCommand(context, row.Commands, "component.set", { { "entities", EntitiesToJson(row.Entities) }, { "component", row.Info.Name },
				{ "values", { { row.Property.Name, PropertyValueToJson(row.Property, value) } } } });
		}

		// Edit opens the one effect the selection plays, when the project has it (a deleted effect, or a handle the project
		// does not know, has nothing to open); reading it is no edit, so the row being read-only (playing, a prefab's locked
		// row) leaves it on.
		const AssetManagerBase* assets = scene.GetAssetManager();
		const bool known = effect->IsValid() && assets && assets->IsHandleValid(*effect);
		const bool editable = !row.Mixed && known;
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		const std::string editId = fmt::format("{}.Edit", row.ProbeKey);
		std::string tooltip;
		if (row.Mixed)
			tooltip = "The selected entities play different effects";
		else if (!effect->IsValid())
			tooltip = "No effect yet: pick one in the field, place one with Shift+A > Effects, or make one with the Content Browser's New > Particle Effect";
		else if (!known)
			tooltip = fmt::format("The effect {} is not in the project (deleted or moved away): pick another in the field", effect->ToString());
		else
			tooltip = "Edit the effect in the Asset tab";
		if (IconButton(editId.c_str(), Icons::Pencil, tooltip.c_str(), editable))
			context.SetInspectedAsset(*effect); // Known to the project above, so it opens
		return true;
	}

	void ComponentDrawResult::Replace(std::string_view property)
	{
		if (!Replaces(property) && ReplacedCount < c_MaxReplaced)
			Replaced[ReplacedCount++] = property;
	}

	bool ComponentDrawResult::Replaces(std::string_view property) const
	{
		for (uint32_t index = 0; index < ReplacedCount; index++)
		{
			if (Replaced[index] == property)
				return true;
		}
		return false;
	}

	void ComponentDrawers::Register(entt::id_type type, ComponentDrawer drawer)
	{
		GetDrawers()[type] = std::move(drawer);
	}

	bool ComponentDrawers::Draw(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
		const ComponentDrawOverrides* overrides, ComponentDrawResult& result)
	{
		const auto it = GetDrawers().find(info.TypeId);
		if (it == GetDrawers().end() || entities.empty())
			return false;
		it->second(context, commands, entities, info, overrides, result);
		return true;
	}

}
