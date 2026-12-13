#include "Panels/JointConnectMenu.h"

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/JointConnect.h"
#include "Editor/SceneCursor.h"
#include "Editor/TransformEdit.h"
#include "Editor/ViewportToolSettings.h"
#include "UI/EditorActions.h"
#include "UI/ItemProbe.h"

#include <Strata/Physics/PhysicsJointSetup.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <vector>

namespace Strata
{

	namespace
	{

		struct JointItem
		{
			PhysicsJointType Type;
			const char* Label;
			const char* Tooltip;
		};

		// Blender's order (Fixed, Point, Hinge, Slider...), with Strata's names.
		constexpr std::array<JointItem, 7> c_JointItems = { {
			{ PhysicsJointType::Hinge, "Hinge", "Turns about the joint's local Y (up): a door, a lever, a gate" },
			{ PhysicsJointType::Fixed, "Fixed", "Welds the bodies together, rigidly or springy: a breakable fence, a stack that holds" },
			{ PhysicsJointType::Slider, "Slider", "Slides along the joint's local Y without turning: a lift, a sliding door, a piston" },
			{ PhysicsJointType::Ball, "Ball", "Turns freely about a point, within a cone: a chain link, a hanging lamp" },
			{ PhysicsJointType::Distance, "Distance", "Keeps the bodies at a length: a rod, a rope or a spring" },
			{ PhysicsJointType::Wheel, "Wheel", "Spins about local X with suspension along local Y: a car's wheel" },
			{ PhysicsJointType::Motor, "Motor", "Drives the body to the joint's pose and velocities: a moving platform, a powered arm" } } };

		const char* GetPivotName(TransformPivot pivot)
		{
			switch (pivot)
			{
				case TransformPivot::ActiveElement: return "ActiveElement";
				case TransformPivot::Cursor: return "Cursor";
				case TransformPivot::Median:
				case TransformPivot::BoundingBoxCenter:
				case TransformPivot::IndividualOrigins:
					break;
			}
			return "MedianPoint";
		}

	}

	namespace JointConnectMenu
	{

		nlohmann::json MakeRequest(const EditorContext& context, PhysicsJointType type, bool chain)
		{
			nlohmann::json entities = nlohmann::json::array();
			for (const UUID id : context.GetSelection())
				entities.push_back(UUIDToJson(id));
			// A chain's joints go between their pairs: the cursor is one point, so a chain takes the median there.
			const TransformPivot pivot = context.GetViewport().GetToolSettings().Pivot;
			nlohmann::json request = { { "entities", std::move(entities) }, { "type", PhysicsJointTypeToString(type) },
				{ "pivot", chain && pivot == TransformPivot::Cursor ? "MedianPoint" : GetPivotName(pivot) } };
			if (const Entity primary = context.GetPrimarySelection())
				request["active"] = UUIDToJson(primary.GetUUID());
			if (chain)
				request["pattern"] = "Chain";
			return request;
		}

		std::optional<std::string> CheckSelection(const EditorContext& context, bool chain)
		{
			const Ref<Scene>& scene = context.GetActiveScene();
			std::vector<Entity> entities;
			if (scene)
			{
				for (const UUID id : context.GetSelection())
				{
					if (const Entity entity = scene->GetEntityByUUID(id))
						entities.push_back(entity);
				}
			}
			if (entities.empty())
				return std::string("Select the bodies to connect: the last one selected is the one the others hang from");
			if (chain && entities.size() < 3)
				return std::string("Select three bodies or more to chain them (two: Connect with Joint)");
			// What physics.connect would make of the request MakeRequest sends, and refuse.
			const Entity primary = context.GetPrimarySelection();
			const Entity active = primary && std::find(entities.begin(), entities.end(), primary) != entities.end() ? primary : entities.back();
			const JointConnect::Pattern pattern = chain ? JointConnect::Pattern::Chain : JointConnect::Pattern::SelectedToActive;
			return JointConnect::Check(entities, JointConnect::Plan(*scene, entities, active, pattern));
		}

		bool Connect(EditorContext& context, const EditorCommandRegistry& commands, PhysicsJointType type, bool chain)
		{
			const nlohmann::json result = RunEditorCommand(context, commands, "physics.connect", MakeRequest(context, type, chain));
			if (!result.is_object() || !result.contains("joints"))
				return false;
			std::vector<UUID> joints;
			for (const nlohmann::json& id : result["joints"])
			{
				if (const std::optional<UUID> uuid = UUIDFromJson(id))
					joints.push_back(*uuid);
			}
			context.SetSelection(std::move(joints));
			// Ready to place, as Blender leaves the new empties: the move gizmo, through the command (the journal shows it).
			if (context.GetViewport().GetToolSettings().Gizmo != GizmoOperation::Translate)
				RunEditorCommand(context, commands, "viewport.setSettings", { { "gizmo", GizmoOperationToString(GizmoOperation::Translate) } });
			return true;
		}

		void DrawItems(EditorContext& context, const EditorCommandRegistry& commands, std::string_view probePrefix, bool chain)
		{
			for (const JointItem& item : c_JointItems)
			{
				if (ImGui::MenuItem(item.Label))
					Connect(context, commands, item.Type, chain);
				ImGui::SetItemTooltip("%s", item.Tooltip);
				UI::ItemProbe::Record(fmt::format("{}.{}", probePrefix, PhysicsJointTypeToString(item.Type)));
			}
		}

		void DrawMenus(EditorContext& context, const EditorCommandRegistry& commands, std::string_view probePrefix)
		{
			const bool playing = context.IsPlaying();
			const std::optional<std::string> problem = CheckSelection(context, false);
			const bool enabled = !problem;
			// Named for what it makes: "Connect" alone could read as parenting.
			const bool open = ImGui::BeginMenu("Connect with Joint", enabled);
			if (problem)
			{
				ImGui::SetItemTooltip("%s", problem->c_str());
			}
			else
			{
				std::string tooltip = playing ? "Physics joints between the selected bodies, in the running game only (Stop forgets them)"
					: "Physics joints between the selected bodies: each one hangs from the last one selected (alone: from the world), at the pivot";
				// The 3D Cursor pivot with the cursor hidden puts the joints halfway: say so before they land there.
				if (context.GetViewport().GetToolSettings().Pivot == TransformPivot::Cursor && !context.GetSceneCursor().Visible)
					tooltip += ". The 3D cursor is hidden: the joints go halfway between the bodies (Shift+right click places it)";
				ImGui::SetItemTooltip("%s", tooltip.c_str());
			}
			UI::ItemProbe::Record(std::string(probePrefix), enabled, 0, problem ? *problem : std::string());
			if (open)
			{
				DrawItems(context, commands, probePrefix, false);
				ImGui::EndMenu();
			}
			const std::optional<std::string> chainProblem = CheckSelection(context, true);
			const bool chain = !chainProblem;
			const std::string chainPrefix = fmt::format("{}.Chain", probePrefix);
			const bool chainOpen = ImGui::BeginMenu("Connect as Joint Chain", chain);
			ImGui::SetItemTooltip("%s", chain ? "A chain from the last one selected, each body joined to the nearest of those left, with the joints between them"
				: chainProblem->c_str());
			UI::ItemProbe::Record(chainPrefix, chain, 0, chainProblem ? *chainProblem : std::string());
			if (chainOpen)
			{
				DrawItems(context, commands, chainPrefix, true);
				ImGui::EndMenu();
			}
		}

	}

}
