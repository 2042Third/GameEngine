#include "UI/ComponentDrawers.h"

#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Physics/PhysicsJointSetup.h>
#include <Strata/Physics/PhysicsSystem.h>
#include <Strata/Physics/PhysicsWorld.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <optional>
#include <string>
#include <variant>

// The Inspector's joint components (Physics > Joints): the live section and setup warnings above a joint's rows, and its Body A
// and Body B rows (UI/ComponentDrawers.h).

namespace Strata::UI
{

	namespace
	{

		// What a joint's coordinate along its main axis is called and measured in (PhysicsJointReading::Value and Speed);
		// null Name for joints without one.
		struct JointCoordinate
		{
			const char* Name = nullptr;
			const char* Unit = "";
			const char* SpeedUnit = "";
		};

		JointCoordinate GetJointCoordinate(PhysicsJointType type)
		{
			switch (type)
			{
				case PhysicsJointType::Hinge: return { "Angle", "\xC2\xB0", "\xC2\xB0/s" };
				case PhysicsJointType::Ball: return { "Twist", "\xC2\xB0", "\xC2\xB0/s" };
				case PhysicsJointType::Slider: return { "Position", " m", " m/s" };
				case PhysicsJointType::Distance: return { "Length", " m", " m/s" };
				case PhysicsJointType::Wheel: return { "Steering", "\xC2\xB0", "\xC2\xB0/s" };
				case PhysicsJointType::Fixed:
				case PhysicsJointType::Motor:
					break;
			}
			return {};
		}

		const char* GetStateLabel(PhysicsJointState state)
		{
			switch (state)
			{
				case PhysicsJointState::Pending: return "Waiting";
				case PhysicsJointState::Active: return "Active";
				case PhysicsJointState::Broken: return "Broken";
				case PhysicsJointState::Disabled: return "Disabled";
			}
			return "Waiting";
		}

		const char* GetStateTooltip(PhysicsJointState state)
		{
			switch (state)
			{
				case PhysicsJointState::Pending: return "Not simulated: its bodies are not built yet, or it is set up so physics cannot simulate it (the "
					"Console says why)";
				case PhysicsJointState::Active: return "Simulated";
				case PhysicsJointState::Broken: return "It broke (or was broken) and stays broken until it is repaired, its component is edited beyond "
					"what scripts drive or it is reactivated";
				case PhysicsJointState::Disabled: return "Not simulated: Enabled is off, or the entity is inactive";
			}
			return "";
		}

		void ValueRow(const char* label, const char* tooltip, const std::string& probe, const std::string& text)
		{
			PropertyLabel(label, tooltip, probe);
			PushFont(EditorFont::Mono, TextSize::Body);
			ImGui::TextUnformatted(text.c_str());
			ImGui::PopFont();
			ItemProbe::Record(probe, true, 0, text);
		}

		// While the scene runs: the joint's state, its coordinate and speed, the force and torque it holds, and Break or Repair.
		void DrawJointLive(EditorContext& context, const EditorCommandRegistry& commands, Entity joint, const ComponentInfo& info)
		{
			Scene& scene = *joint.GetScene();
			PhysicsSystem* physics = scene.GetSystem<PhysicsSystem>();
			PhysicsWorld* world = physics ? physics->GetWorld() : nullptr;
			// The last step's readings without applying the scene's pending changes (drawing changes nothing).
			const std::optional<PhysicsJointReading> reading = world ? world->GetJointState(joint) : std::nullopt;
			const ThemeColors& colors = GetThemeColors();
			const std::string probe = fmt::format("Inspector.{}.Live", info.Name);
			if (!reading)
			{
				ImGui::TextColored(colors.TextSecondary, "%s  Not simulated: the scene has no physics", Icons::Info);
				ItemProbe::Record(probe + ".State", true, 0, "None");
				return;
			}
			if (!BeginPropertyTable("Inspector.Joint.Live"))
				return;
			PropertyLabel("State", GetStateTooltip(reading->State), probe + ".State");
			const ImVec4& stateColor = reading->State == PhysicsJointState::Active ? colors.Text
				: (reading->State == PhysicsJointState::Broken ? colors.Warning : colors.TextSecondary);
			const char* stateLabel = GetStateLabel(reading->State);
			ImGui::TextColored(stateColor, "%s", stateLabel);
			ItemProbe::Record(probe + ".State", true, ImGui::GetColorU32(stateColor), stateLabel);
			const JointCoordinate coordinate = GetJointCoordinate(reading->Type);
			if (coordinate.Name)
			{
				ValueRow(coordinate.Name, "Where the joint is along its main axis (the pose it was placed in is 0)", probe + ".Value",
					fmt::format("{:.2f}{}", reading->Value, coordinate.Unit));
				ValueRow(reading->Type == PhysicsJointType::Wheel ? "Spin" : "Speed", "How fast that changes (a wheel: how fast it spins about its axle)",
					probe + ".Speed", fmt::format("{:.2f}{}", reading->Speed, coordinate.SpeedUnit));
			}
			ValueRow("Force", "The force the joint holds its bodies together with, in the last step (Break Force is compared with it)", probe + ".Force",
				fmt::format("{:.1f} N", glm::length(reading->Force)));
			ValueRow("Torque", "The torque the joint holds, in the last step (Break Torque is compared with it)", probe + ".Torque",
				fmt::format("{:.1f} N\xC2\xB7m", glm::length(reading->Torque)));
			EndPropertyTable();

			// Breaking and repairing change the running game only (play.stop forgets them), through the commands an agent uses.
			const nlohmann::json parameters = { { "entity", UUIDToJson(joint.GetUUID()) } };
			if (reading->State == PhysicsJointState::Broken)
			{
				const std::string label = fmt::format("{}  Repair", Icons::Wrench);
				const bool repair = ImGui::Button(label.c_str());
				ImGui::SetItemTooltip("Make the joint again at the joint entity's pose now (physics.repairJoint)");
				ItemProbe::Record(probe + ".Repair", true, 0, label);
				if (repair)
					RunEditorCommand(context, commands, "physics.repairJoint", parameters);
			}
			else if (reading->State == PhysicsJointState::Active)
			{
				const std::string label = fmt::format("{}  Break", Icons::Unlink);
				const bool breakJoint = ImGui::Button(label.c_str());
				ImGui::SetItemTooltip("Break the joint as if it had to hold more than its Break Force; scripts hear of it (physics.breakJoint)");
				ItemProbe::Record(probe + ".Break", true, 0, label);
				if (breakJoint)
					RunEditorCommand(context, commands, "physics.breakJoint", parameters);
			}
		}

		// The entity an empty Body B stands for, for its row: "Door (parent)", or what is missing.
		std::string DescribeImplicitBodyB(Entity joint, const PhysicsJointSetup& setup)
		{
			if (!setup.BodyB)
				return "None: no body above";
			if (setup.BodyB == joint)
				return fmt::format("{} (this entity)", setup.BodyB.GetName());
			return fmt::format("{} ({})", setup.BodyB.GetName(), setup.BodyB == joint.GetParent() ? "parent" : "above");
		}

	}

	void DrawPhysicsJoint(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
		const ComponentDrawOverrides*, ComponentDrawResult&)
	{
		if (entities.size() != 1)
			return;
		const Entity joint = entities.front();
		const Scene& scene = *joint.GetScene();
		if (scene.IsRunning())
		{
			DrawJointLive(context, commands, joint, info);
			ImGui::Spacing();
			return;
		}
		// What physics would refuse, before anything runs (the gizmo shows it in the warning color).
		const std::optional<PhysicsJointSetup> setup = DescribeJointSetup(joint);
		if (setup && !setup->Problem.empty())
		{
			const std::string probe = fmt::format("Inspector.{}.Problem", info.Name);
			Banner(probe.c_str(), Icons::TriangleAlert, fmt::format("Not simulated: this joint {}.", setup->Problem), GetThemeColors().Warning);
		}
	}

	bool DrawJointBody(EditorContext& context, const PropertyDrawContext& row)
	{
		const UUID* reference = std::get_if<UUID>(&row.Value);
		if (row.Entities.size() != 1 || row.Mixed || !reference)
			return false;
		const Entity joint = row.Entities.front();
		const std::optional<PhysicsJointSetup> setup = DescribeJointSetup(joint);
		if (!setup)
			return false;
		const bool isBodyA = row.Property.Name == "BodyA";
		Scene& scene = *joint.GetScene();

		const ImGuiStyle& style = ImGui::GetStyle();
		const float buttonWidth = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
		const std::string noneLabel = isBodyA ? std::string("World") : DescribeImplicitBodyB(joint, *setup);
		PropertyWidgetOptions options;
		options.ProbeKey = row.ProbeKey;
		options.NoneLabel = noneLabel;
		options.TrailingWidth = buttonWidth * (isBodyA ? 2.0f : 1.0f);
		PropertyValue value = row.Value;
		ImGui::BeginDisabled(row.Disabled);
		const PropertyEditResult result = DrawPropertyWidget(row.Property, value, scene, options);
		ImGui::EndDisabled();
		if (result.Changed)
		{
			RunEditorCommand(context, row.Commands, "component.set", { { "entities", { UUIDToJson(joint.GetUUID()) } }, { "component", row.Info.Name },
				{ "values", { { row.Property.Name, PropertyValueToJson(row.Property, value) } } } });
		}

		// Select: the entity the row names, or the body an empty Body B stands for (the world has none to select).
		const Entity named = reference->IsValid() ? scene.GetEntityByUUID(*reference) : (isBodyA ? Entity() : setup->BodyB);
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		const std::string selectId = fmt::format("{}.Select", row.ProbeKey);
		const std::string selectTooltip = named ? fmt::format("Select '{}'", named.GetName()) : std::string(isBodyA ? "The world: nothing to select" : "No body to select");
		if (IconButton(selectId.c_str(), Icons::SquareArrowOutUpRight, selectTooltip.c_str(), static_cast<bool>(named)))
			context.Select(named.GetUUID());
		if (!isBodyA)
			return true;

		// Swap: Body A becomes what the joint holds and Body B what it hangs from. The world cannot be held, and a body that
		// cannot be resolved is no swap.
		const bool swappable = !row.Disabled && reference->IsValid() && setup->BodyA && setup->BodyB;
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		const std::string swapId = fmt::format("{}.Swap", row.ProbeKey);
		const char* swapTooltip = swappable ? "Swap Body A and Body B (the joint entity stays where it is)"
			: (reference->IsValid() ? "Both bodies must exist to swap them" : "Body A is the world: a joint cannot hold the world");
		if (IconButton(swapId.c_str(), Icons::ArrowUpDown, swapTooltip, swappable))
		{
			// Body A becomes the body Body B resolves to (a collider child stands for it as well).
			RunEditorCommand(context, row.Commands, "component.set", { { "entities", { UUIDToJson(joint.GetUUID()) } }, { "component", row.Info.Name },
				{ "values", { { "BodyA", UUIDToJson(setup->BodyB.GetUUID()) }, { "BodyB", UUIDToJson(*reference) } } } });
		}
		return true;
	}

}
