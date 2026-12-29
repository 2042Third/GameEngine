#include "UI/ComponentDrawers.h"

#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Physics/PhysicsJointSetup.h>
#include <Strata/Physics/PhysicsSystem.h>
#include <Strata/Physics/PhysicsWorld.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// The Inspector's joint components (Physics > Joints): the live section and setup warnings above a joint's rows, its Body A
// and Body B rows, and what keeps a joint's body from where the joint takes it (UI/ComponentDrawers.h).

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
			const char* Tooltip = "";
		};

		constexpr const char* c_FromPlacedPose = "Where the joint is along its main axis: the pose it was placed in is 0";

		JointCoordinate GetJointCoordinate(PhysicsJointType type)
		{
			switch (type)
			{
				case PhysicsJointType::Hinge: return { "Angle", "\xC2\xB0", "\xC2\xB0/s", c_FromPlacedPose };
				case PhysicsJointType::Ball: return { "Twist", "\xC2\xB0", "\xC2\xB0/s", "The twist about local Y: the pose it was placed in is 0" };
				case PhysicsJointType::Slider: return { "Position", " m", " m/s", c_FromPlacedPose };
				case PhysicsJointType::Distance: return { "Length", " m", " m/s", "The length between the two anchors now" };
				case PhysicsJointType::Wheel: return { "Steering", "\xC2\xB0", "\xC2\xB0/s", "The steering angle about local Y: straight ahead is 0" };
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
					"warning below says why)";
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

		// The setup problem (DescribeJointSetup) as a warning banner: "Not simulated: this joint ...", or, for an entity with
		// several joint components, which one physics simulates.
		void DrawSetupProblem(Entity joint, const ComponentInfo& info, const PhysicsJointSetup& setup)
		{
			if (setup.Kind == JointSetupProblem::None)
				return;
			const std::string probe = fmt::format("Inspector.{}.Problem", info.Name);
			std::string text = fmt::format("Not simulated: this joint {}.", setup.Problem);
			if (setup.Kind == JointSetupProblem::SeveralJoints)
			{
				// The first component is simulated: its banner is no "Not simulated".
				const bool simulated = info.Name == GetJointComponentName(setup.Type);
				text = simulated ? fmt::format("Physics simulates this joint only: '{}' has other joint components, which it ignores (move them to entities of "
					"their own).", joint.GetName())
					: fmt::format("Not simulated: physics simulates only this entity's {} Joint (move this joint to an entity of its own).",
						PhysicsJointTypeToString(setup.Type));
			}
			Banner(probe.c_str(), Icons::TriangleAlert, text, GetThemeColors().Warning);
		}

		// While editing, under a body scaled other than 1 (a door is a cube scaled into shape): the joint's Transform rows are in
		// that scaled space, so its position and axis in the world, which physics takes (it ignores scale), are shown too.
		void DrawScaledParentNote(Entity joint, const ComponentInfo& info)
		{
			const Entity parent = joint.GetParent();
			if (!parent)
				return;
			const Scene& scene = *joint.GetScene();
			glm::vec3 translation;
			glm::quat rotation;
			glm::vec3 scale;
			if (!Math::DecomposeTransform(scene.GetWorldTransform(parent), translation, rotation, scale)
				|| Math::IsNearlyEqual(scale, glm::vec3(1.0f), 1e-3f))
				return;
			const glm::mat4 world = scene.GetWorldTransform(joint);
			const glm::vec3 position(world[3]);
			const glm::vec3 axis = glm::length(glm::vec3(world[1])) > 0.0f ? glm::normalize(glm::vec3(world[1])) : glm::vec3(0.0f, 1.0f, 0.0f);
			const std::string probe = fmt::format("Inspector.{}.Scaled", info.Name);
			const std::string text = fmt::format("'{}' is scaled ({:.3g}, {:.3g}, {:.3g}), so this joint's Transform is in its stretched space. In the world the "
				"joint sits at ({:.2f}, {:.2f}, {:.2f}) m, its local Y along ({:.2f}, {:.2f}, {:.2f}): move and turn it with the gizmo in World space.", parent.GetName(),
				scale.x, scale.y, scale.z, position.x, position.y, position.z, axis.x, axis.y, axis.z);
			Banner(probe.c_str(), Icons::Info, text, GetThemeColors().TextSecondary);
		}

		// What keeps a driven joint from its target: "Held at 48 of 95 degrees by 'Hall South 2'", or without a target (a motor
		// without limits) "Held at 48 degrees by ...".
		std::string DescribeHeld(const PhysicsJointReading& reading, const PhysicsJointDrive& drive, PhysicsJointType type)
		{
			const bool hinge = type == PhysicsJointType::Hinge;
			const auto number = [hinge](float value) { return hinge ? fmt::format("{:.0f}", value) : fmt::format("{:.2f}", value); };
			return fmt::format("Held at {}{} {} by '{}'", number(reading.Value), drive.Target ? " of " + number(*drive.Target) : std::string(),
				hinge ? "degrees" : "m", drive.HeldBy.GetName());
		}

		// A door that stops half way names the wall it stands against; a click selects that. The line comes and goes as the door
		// does, so a joint whose drive has a target keeps its room under the buttons: the rows below stay in place.
		void KeepHeldRow()
		{
			ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.y * 2.0f));
		}

		// `joint`: its name, where the line may be one of several; empty: it is clear which one is meant.
		void DrawJointHeld(EditorContext& context, const PhysicsJointReading& reading, const PhysicsJointDrive& drive, const std::string& probe, std::string_view joint = {})
		{
			std::string text = DescribeHeld(reading, drive, reading.Type);
			if (!joint.empty())
				text = fmt::format("{}: {}", joint, text);
			Banner(probe.c_str(), Icons::TriangleAlert, text, GetThemeColors().Warning);
			ItemTooltip("What it touches keeps the joint from where its spring or motor takes it. Click to select that");
			if (ImGui::IsItemClicked())
				context.Select(drive.HeldBy.GetUUID());
		}

		// While the scene runs: the joint's state, its coordinate and speed, the force and torque it holds, the setup problem
		// while physics does not simulate it, Break or Repair, and what the joint stands against short of its drive's target.
		void DrawJointLive(EditorContext& context, const EditorCommandRegistry& commands, Entity joint, const ComponentInfo& info,
			const PhysicsJointSetup& setup)
		{
			Scene& scene = *joint.GetScene();
			PhysicsSystem* physics = scene.GetSystem<PhysicsSystem>();
			PhysicsWorld* world = physics ? physics->GetWorld() : nullptr;
			const ThemeColors& colors = GetThemeColors();
			const std::string probe = fmt::format("Inspector.{}.Live", info.Name);
			if (!world)
			{
				ImGui::TextColored(colors.TextSecondary, "%s  Not simulated: the scene has no physics", Icons::Info);
				ItemProbe::Record(probe + ".State", true, 0, "None");
				return;
			}
			// The last step's readings without applying the scene's pending changes (drawing changes nothing). A joint physics has
			// not taken in yet (made or added while playing, before the next step) has none: it waits.
			const std::optional<PhysicsJointReading> reading = world->GetJointState(joint);
			const PhysicsJointState state = reading ? reading->State : PhysicsJointState::Pending;
			if (BeginPropertyTable("Inspector.Joint.Live"))
			{
				PropertyLabel("State", reading ? GetStateTooltip(state) : "Not simulated yet: physics takes the joint in at its next step", probe + ".State");
				const ImVec4& stateColor = state == PhysicsJointState::Active ? colors.Text : (state == PhysicsJointState::Broken ? colors.Warning : colors.TextSecondary);
				const char* stateLabel = GetStateLabel(state);
				ImGui::TextColored(stateColor, "%s", stateLabel);
				ItemProbe::Record(probe + ".State", true, ImGui::GetColorU32(stateColor), stateLabel);
				// Readings only of a joint physics holds: a broken door's "0.00" would read as closed.
				const bool active = state == PhysicsJointState::Active;
				const auto shown = [active](std::string text) { return active ? std::move(text) : std::string("\xE2\x80\x93"); };
				const JointCoordinate coordinate = GetJointCoordinate(setup.Type);
				if (coordinate.Name)
				{
					ValueRow(coordinate.Name, coordinate.Tooltip, probe + ".Value", shown(fmt::format("{:.2f}{}", reading ? reading->Value : 0.0f, coordinate.Unit)));
					ValueRow(setup.Type == PhysicsJointType::Wheel ? "Spin" : "Speed", "How fast that changes (a wheel: how fast it spins about its axle)",
						probe + ".Speed", shown(fmt::format("{:.2f}{}", reading ? reading->Speed : 0.0f, coordinate.SpeedUnit)));
				}
				ValueRow("Force", "The force the joint holds its bodies together with, in the last step (Break Force is compared with it)", probe + ".Force",
					shown(fmt::format("{:.1f} N", reading ? glm::length(reading->Force) : 0.0f)));
				ValueRow("Torque", "The torque the joint holds, in the last step (Break Torque is compared with it)", probe + ".Torque",
					shown(fmt::format("{:.1f} N\xC2\xB7m", reading ? glm::length(reading->Torque) : 0.0f)));
				EndPropertyTable();
			}
			// Why it waits, where the person looks rather than in the Console.
			if (setup.Kind == JointSetupProblem::SeveralJoints || (state == PhysicsJointState::Pending && setup.Kind != JointSetupProblem::None))
				DrawSetupProblem(joint, info, setup);

			// Breaking and repairing change the running game only (play.stop forgets them), through the commands an agent uses.
			const nlohmann::json parameters = { { "entity", UUIDToJson(joint.GetUUID()) } };
			if (state == PhysicsJointState::Broken)
			{
				const std::string label = fmt::format("{}  Repair", Icons::Wrench);
				const bool repair = ImGui::Button(label.c_str());
				UI::ItemTooltip("Make the joint again at the joint entity's pose now (physics.repairJoint)");
				ItemProbe::Record(probe + ".Repair", true, 0, label);
				if (repair)
					RunEditorCommand(context, commands, "physics.repairJoint", parameters);
			}
			else if (state == PhysicsJointState::Active)
			{
				const std::string label = fmt::format("{}  Break", Icons::Unlink);
				const bool breakJoint = ImGui::Button(label.c_str());
				UI::ItemTooltip("Break the joint as if it had to hold more than its Break Force; scripts hear of it (physics.breakJoint)");
				ItemProbe::Record(probe + ".Break", true, 0, label);
				if (breakJoint)
					RunEditorCommand(context, commands, "physics.breakJoint", parameters);
				if (const PhysicsJointDrive drive = world->GetJointDrive(joint); drive.HeldBy)
					DrawJointHeld(context, *reading, drive, probe + ".Held");
				else if (drive.Target)
					KeepHeldRow();
			}
		}

		// The entity an empty Body B stands for, for its row: "Door (parent)", or what is missing.
		// Its own walk up from the joint, not the setup's Body B: once Body B names a body (after Swap), the picker's empty row
		// still says what choosing it would hold.
		std::string DescribeImplicitBodyB(Entity joint)
		{
			const Entity body = FindImplicitBodyB(joint);
			if (!body)
				return "None: no body above";
			if (body == joint)
				return fmt::format("{} (this entity)", body.GetName());
			return fmt::format("{} ({})", body.GetName(), body == joint.GetParent() ? "parent" : "above");
		}

	}

	void DrawPhysicsJoint(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
		const ComponentDrawOverrides*, ComponentDrawResult&)
	{
		if (entities.size() != 1)
			return;
		const Entity joint = entities.front();
		const std::optional<PhysicsJointSetup> setup = DescribeJointSetup(joint);
		if (!setup)
			return;
		if (joint.GetScene()->IsRunning())
		{
			DrawJointLive(context, commands, joint, info, *setup);
			ImGui::Spacing();
			return;
		}
		// What physics would refuse, before anything runs (the gizmo shows it in the warning color).
		DrawSetupProblem(joint, info, *setup);
		DrawScaledParentNote(joint, info);
	}

	void DrawRigidBody(EditorContext& context, const EditorCommandRegistry&, std::span<const Entity> entities, const ComponentInfo& info,
		const ComponentDrawOverrides*, ComponentDrawResult&)
	{
		if (entities.size() != 1 || !entities.front().GetScene()->IsRunning())
			return;
		const Entity body = entities.front();
		// What never moves is held by no joint, and may be the parent of a whole level.
		if (body.GetComponent<RigidBodyComponent>().Type == RigidBodyType::Static)
			return;
		PhysicsSystem* physics = body.GetScene()->GetSystem<PhysicsSystem>();
		const PhysicsWorld* world = physics ? physics->GetWorld() : nullptr;
		if (!world)
			return;
		// The joints that hold this body from it or right below it, where physics.connect puts them: a click on a door in the
		// Scene view selects the door, not its hinge.
		struct DrivenJoint
		{
			Entity Joint;
			PhysicsJointReading Reading;
			PhysicsJointDrive Drive;
		};
		std::vector<DrivenJoint> driven;
		const auto add = [&driven, body, world](Entity joint)
		{
			const std::optional<PhysicsJointSetup> setup = DescribeJointSetup(joint);
			if (!setup || (setup->BodyA != body && setup->BodyB != body))
				return;
			const std::optional<PhysicsJointReading> reading = world->GetJointState(joint);
			if (!reading || reading->State != PhysicsJointState::Active)
				return;
			const PhysicsJointDrive drive = world->GetJointDrive(joint);
			if (drive.HeldBy || drive.Target)
				driven.push_back({ joint, *reading, drive });
		};
		add(body);
		for (const Entity child : body.GetChildren())
			add(child);
		bool drawn = false;
		for (const DrivenJoint& joint : driven)
		{
			if (!joint.Drive.HeldBy)
				continue;
			drawn = true;
			DrawJointHeld(context, joint.Reading, joint.Drive, fmt::format("Inspector.{}.Held.{}", info.Name, joint.Joint.GetUUID().ToString()),
				driven.size() > 1 ? joint.Joint.GetName() : std::string());
		}
		if (!drawn && !driven.empty())
			KeepHeldRow();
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
		const std::string noneLabel = isBodyA ? std::string("World") : DescribeImplicitBodyB(joint);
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
		std::string selectTooltip;
		if (named)
			selectTooltip = fmt::format("Select '{}'", named.GetName());
		else if (reference->IsValid())
			selectTooltip = fmt::format("'{}' does not exist: nothing to select", reference->ToString());
		else
			selectTooltip = isBodyA ? "The world: nothing to select" : "No body to select";
		if (IconButton(selectId.c_str(), Icons::MousePointerClick, selectTooltip.c_str(), static_cast<bool>(named)))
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
