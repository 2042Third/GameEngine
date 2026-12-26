#include "UI/EntityIcons.h"

#include "UI/Icons.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Audio/AudioComponents.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Physics/PhysicsJointComponents.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/SceneHierarchy.h>
#include <Strata/Scripting/ScriptingComponents.h>
#include <Strata/VFX/VFXComponents.h>

#include <string_view>

namespace Strata::UI
{

	namespace
	{

		// The icon of an entity's joint component (the first in physics' order, the one it simulates), or null.
		const char* GetJointIcon(const entt::registry& registry, entt::entity entity)
		{
			if (registry.all_of<FixedJointComponent>(entity))
				return Icons::Paperclip;
			if (registry.all_of<HingeJointComponent>(entity))
				return Icons::DoorOpen;
			if (registry.all_of<SliderJointComponent>(entity))
				return Icons::MoveVertical;
			if (registry.all_of<BallJointComponent>(entity))
				return Icons::Orbit;
			if (registry.all_of<DistanceJointComponent>(entity))
				return Icons::Cable;
			if (registry.all_of<WheelJointComponent>(entity))
				return Icons::Disc3;
			if (registry.all_of<MotorJointComponent>(entity))
				return Icons::Cog;
			return nullptr;
		}

		struct ComponentIcon
		{
			std::string_view Name;
			const char* Icon;
		};

		// By registered component name; components of games and modules get the generic icon.
		constexpr ComponentIcon c_ComponentIcons[] = {
			{ "Transform", Icons::Move3d },
			{ "Tag", Icons::Tag },
			{ "PrefabInstance", Icons::Package },
			{ "Camera", Icons::Video },
			{ "MeshRenderer", Icons::Box },
			{ "DirectionalLight", Icons::Sun },
			{ "PointLight", Icons::Lightbulb },
			{ "SpotLight", Icons::Flashlight },
			{ "RectLight", Icons::LampCeiling },
			{ "LightSurface", Icons::RectangleHorizontal },
			{ "SkyLight", Icons::CloudSun },
			{ "PostProcess", Icons::Aperture },
			{ "Decal", Icons::Sticker },
			{ "PlanarReflection", Icons::MirrorRectangular },
			{ "Text", Icons::Type },
			{ "RigidBody", Icons::Weight },
			{ "BoxCollider", Icons::Cuboid },
			{ "SphereCollider", Icons::Globe },
			{ "CapsuleCollider", Icons::Pill },
			{ "MeshCollider", Icons::Shapes },
			{ "CharacterController", Icons::PersonStanding },
			{ "FixedJoint", Icons::Paperclip },
			{ "HingeJoint", Icons::DoorOpen },
			{ "SliderJoint", Icons::MoveVertical },
			{ "BallJoint", Icons::Orbit },
			{ "DistanceJoint", Icons::Cable },
			{ "WheelJoint", Icons::Disc3 },
			{ "MotorJoint", Icons::Cog },
			{ "AudioSource", Icons::Volume2 },
			{ "AudioListener", Icons::Ear },
			{ "ParticleSystem", Icons::Flame },
			{ "Skin", Icons::PersonStanding },
			{ "Animator", Icons::Bone },
			{ "AttachToJoint", Icons::Link },
			{ "Script", Icons::FileCode },
			{ "UICanvas", Icons::AppWindow },
			{ "UIRect", Icons::Frame },
			{ "UIImage", Icons::Image },
			{ "UIText", Icons::Type },
			{ "UISelectable", Icons::MousePointerClick },
			{ "UIButton", Icons::RectangleHorizontal },
			{ "UIToggle", Icons::ToggleRight },
			{ "UISlider", Icons::SlidersHorizontal },
			{ "UILayout", Icons::LayoutGrid },
			{ "UIInputField", Icons::TextCursorInput },
			{ "UIMask", Icons::Crop }
		};

	}

	const char* GetComponentIcon(const ComponentInfo& component)
	{
		for (const ComponentIcon& entry : c_ComponentIcons)
		{
			if (entry.Name == component.Name)
				return entry.Icon;
		}
		return Icons::Puzzle;
	}

	const char* GetEntityIcon(const entt::registry& registry, entt::entity entity)
	{
		// What an entity is, most telling first: a camera or a light with a mesh is still a camera or a light.
		if (registry.all_of<CameraComponent>(entity))
			return Icons::Video;
		if (registry.all_of<DirectionalLightComponent>(entity))
			return Icons::Sun;
		if (registry.all_of<PointLightComponent>(entity))
			return Icons::Lightbulb;
		if (registry.all_of<SpotLightComponent>(entity))
			return Icons::Flashlight;
		if (registry.all_of<RectLightComponent>(entity))
			return Icons::LampCeiling;
		if (registry.all_of<SkyLightComponent>(entity))
			return Icons::CloudSun;
		if (registry.all_of<PostProcessComponent>(entity))
			return Icons::Aperture;
		if (registry.all_of<DecalComponent>(entity))
			return Icons::Sticker;
		if (registry.all_of<PlanarReflectionComponent>(entity))
			return Icons::MirrorRectangular;
		// An effect with a mesh (a torch, a brazier) still reads as its effect.
		if (registry.all_of<ParticleSystemComponent>(entity))
			return Icons::Flame;
		// UI elements by the widget they are (a button with a script or a click sound is still a button), as the Hierarchy's
		// UI presets show them; a rect alone, a container, falls through to the plain icons.
		if (registry.all_of<UICanvasComponent>(entity))
			return Icons::AppWindow;
		if (registry.all_of<UIInputFieldComponent>(entity))
			return Icons::TextCursorInput;
		if (registry.all_of<UISliderComponent>(entity))
			return Icons::SlidersHorizontal;
		if (registry.all_of<UIToggleComponent>(entity))
			return Icons::ToggleRight;
		if (registry.all_of<UIButtonComponent>(entity))
			return Icons::RectangleHorizontal;
		if (registry.all_of<UITextComponent>(entity))
			return Icons::Type;
		if (registry.all_of<UILayoutComponent>(entity))
			return Icons::LayoutGrid;
		if (registry.all_of<UIImageComponent>(entity))
			return Icons::Image;
		// A character with a mesh, a voice or a script is a character.
		if (registry.all_of<CharacterControllerComponent>(entity))
			return Icons::PersonStanding;
		if (registry.all_of<AudioSourceComponent>(entity))
			return Icons::Volume2;
		if (registry.all_of<AudioListenerComponent>(entity))
			return Icons::Ear;
		if (registry.all_of<TextComponent>(entity))
			return Icons::Type;
		if (registry.all_of<AnimatorComponent>(entity))
			return Icons::Bone;
		if (registry.all_of<MeshRendererComponent>(entity))
			return Icons::Box;
		if (registry.all_of<PrefabInstanceComponent>(entity))
			return Icons::Package;
		if (registry.all_of<RigidBodyComponent>(entity))
			return Icons::Weight;
		// A physics joint is an entity of its own under the body it holds: its type tells the rows apart (a body that also
		// carries a joint reads as the body above).
		if (const char* joint = GetJointIcon(registry, entity))
			return joint;
		if (registry.all_of<ScriptComponent>(entity))
			return Icons::FileCode;
		// Nothing but a transform: a group of its children, or an empty placeholder. Both get a full-size glyph, so the row
		// does not read as having no icon.
		const HierarchyComponent* hierarchy = registry.try_get<HierarchyComponent>(entity);
		return hierarchy && hierarchy->ChildCount > 0 ? Icons::Folder : Icons::SquareDashed;
	}

}
