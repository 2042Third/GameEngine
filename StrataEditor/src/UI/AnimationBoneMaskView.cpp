// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_Skeleton.cpp (bone mask
// editing: weights per bone, feathering, colors on the skeleton)
#include "UI/AnimationBoneMaskView.h"

#include "Editor/AnimationGraphEdit.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/Graph/AnimationGraphBinding.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cfloat>
#include <optional>
#include <string>

namespace Strata
{

	namespace
	{

		nlohmann::json MaskToJson(const AnimationGraphBoneMask& mask)
		{
			nlohmann::json weights = nlohmann::json::array();
			for (const AnimationGraphBoneMaskWeight& weight : mask.Weights)
				weights.push_back({ { "Joint", weight.Joint }, { "Weight", FloatToJson(weight.Weight) } });
			return { { "Default", FloatToJson(mask.DefaultWeight) }, { "Weights", std::move(weights) } };
		}

		const PropertyInfo& GetWeightInfo()
		{
			static const PropertyInfo s_Weight = { .Name = "Weight", .Tooltip = "How much of the masked pose the joint takes: 0 none, 1 all",
				.Type = PropertyType::Float, .Flags = PropertyFlags::Slider, .Min = 0.0f, .Max = 1.0f, .Speed = 0.01f };
			return s_Weight;
		}

	}

	ImVec4 AnimationBoneMaskView::GetWeightColor(float weight)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float t = std::clamp(weight, 0.0f, 1.0f);
		const ImVec4& low = colors.TextDisabled;
		const ImVec4& high = colors.Accent;
		return ImVec4(low.x + (high.x - low.x) * t, low.y + (high.y - low.y) * t, low.z + (high.z - low.z) * t, 1.0f);
	}

	std::vector<float> AnimationBoneMaskView::ComputeWeights(const AnimationGraphBoneMask& mask, const Skeleton& skeleton)
	{
		std::vector<float> weights(skeleton.GetJointCount(), mask.DefaultWeight);
		for (const AnimationGraphBoneMaskWeight& weight : mask.Weights)
		{
			const JointIndex joint = skeleton.FindJoint(weight.Joint);
			if (joint != c_NoJoint)
				weights[joint] = weight.Weight;
		}
		AnimationGraphBinding::FeatherWeights(skeleton.GetParents(), weights);
		return weights;
	}

	void AnimationBoneMaskView::BuildRows(const Ref<const Skeleton>& skeletonRef)
	{
		const Skeleton& skeleton = *skeletonRef;
		// Depth first, so that every joint is drawn under its parent (joints are stored parents first, not as a tree).
		m_Rows.clear();
		const uint32_t count = skeleton.GetJointCount();
		std::vector<std::vector<JointIndex>> children(count);
		std::vector<JointIndex> roots;
		for (uint32_t joint = 0; joint < count; joint++)
		{
			const JointIndex parent = skeleton.GetParent(static_cast<JointIndex>(joint));
			if (parent == c_NoJoint || parent >= count)
				roots.push_back(static_cast<JointIndex>(joint));
			else
				children[parent].push_back(static_cast<JointIndex>(joint));
		}
		std::vector<JointRow> pending;
		for (size_t root = roots.size(); root-- > 0;)
			pending.push_back({ roots[root], 0 });
		while (!pending.empty())
		{
			const JointRow row = pending.back();
			pending.pop_back();
			m_Rows.push_back(row);
			const std::vector<JointIndex>& below = children[row.Joint];
			for (size_t child = below.size(); child-- > 0;)
				pending.push_back({ below[child], row.Depth + 1 });
		}
		m_RowsSkeleton = skeletonRef;
	}

	void AnimationBoneMaskView::RequestMask(const AnimationGraphBoneMask& mask)
	{
		Request("setBoneMask", { { "name", mask.Name }, { "mask", MaskToJson(mask) } });
	}

	void AnimationBoneMaskView::RequestJoint(const AnimationGraphBoneMask& mask, const std::string& joint, std::optional<float> weight)
	{
		AnimationGraphBoneMask changed = mask;
		const auto entry = std::find_if(changed.Weights.begin(), changed.Weights.end(), [&joint](const AnimationGraphBoneMaskWeight& item) { return item.Joint == joint; });
		if (!weight)
		{
			if (entry != changed.Weights.end())
				changed.Weights.erase(entry);
		}
		else if (entry != changed.Weights.end())
		{
			entry->Weight = *weight;
		}
		else
		{
			changed.Weights.push_back({ joint, *weight });
		}
		RequestMask(changed);
	}

	void AnimationBoneMaskView::Request(std::string action, nlohmann::json parameters)
	{
		// One edit per frame: the document it changes is drawn again before the next.
		if (!m_Pending)
			m_Pending = PendingEdit { std::move(action), std::move(parameters) };
	}

	void AnimationBoneMaskView::DrawMasks(AnimationGraphEditorState& state, const AnimationGraphDocument& document)
	{
		const AnimationGraphData& data = *document.Data;
		const int32_t chosen = data.FindBoneMask(state.GetBoneMask());
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Mask");
		ImGui::SameLine();
		// The combo leaves room for its two buttons in a narrow panel (docked beside the Hierarchy).
		const ImGuiStyle& style = ImGui::GetStyle();
		const float buttons = 2.0f * (ImGui::GetFrameHeight() + style.ItemSpacing.x);
		ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x - buttons, ImGui::GetFontSize() * 4.0f, ImGui::GetFontSize() * 12.0f));
		if (ImGui::BeginCombo("##Mask", chosen >= 0 ? state.GetBoneMask().c_str() : "None"))
		{
			for (const AnimationGraphBoneMask& mask : data.BoneMasks)
			{
				if (ImGui::Selectable(mask.Name.c_str(), mask.Name == state.GetBoneMask()))
					state.SetBoneMask(mask.Name);
			}
			ImGui::EndCombo();
		}
		UI::ItemProbe::Record("AnimationGraph.BoneMasks.Mask", true, 0, chosen >= 0 ? state.GetBoneMask() : std::string());
		ImGui::SameLine();
		if (UI::IconButton("AnimationGraph.BoneMasks.Add", Icons::Plus, "Adds a bone mask"))
		{
			std::string name = "Mask";
			for (uint32_t number = 2; data.FindBoneMask(name) >= 0; number++)
				name = fmt::format("Mask{}", number);
			AnimationGraphBoneMask mask;
			mask.Name = name;
			RequestMask(mask);
			state.SetBoneMask(name);
		}
		ImGui::SameLine();
		if (UI::IconButton("AnimationGraph.BoneMasks.Delete", Icons::Trash2, "Deletes the bone mask (asks first when properties name it)", chosen >= 0)
			&& chosen >= 0)
		{
			// Asked only on a click: the uses are looked up then, never per frame.
			std::vector<AnimationGraphEdit::Reference> uses = document.Registry
				? AnimationGraphEdit::FindReferences(data, *document.Registry, AnimationPropertyRole::BoneMask, state.GetBoneMask())
				: std::vector<AnimationGraphEdit::Reference>();
			if (uses.empty())
			{
				Request("setBoneMask", { { "name", state.GetBoneMask() }, { "mask", nullptr } });
			}
			else
			{
				m_DeleteName = state.GetBoneMask();
				m_DeleteUses = std::move(uses);
				m_OpenDeleteQuestion = true;
			}
		}
		DrawDeleteQuestion(state, data);
		// On the same line while it fits, else on a line of its own.
		ImGui::SameLine();
		if (ImGui::GetContentRegionAvail().x < UI::ChipWidth(Icons::Eye, "Viewport"))
			ImGui::NewLine();
		UI::ToggleChip("AnimationGraph.BoneMasks.ShowInViewport", Icons::Eye, "Viewport", &m_ShowInViewport,
			"Colors the selected animator's joints in the Scene view by their weight in the mask");

		// The chosen mask's name: a rename renames the properties that name it too (one renameBoneMask edit).
		if (chosen >= 0)
		{
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Name");
			ImGui::SameLine();
			std::string text;
			const std::string& name = data.BoneMasks[static_cast<size_t>(chosen)].Name;
			// The field belongs to the mask: typing in it and choosing another mask drops what was typed.
			ImGui::PushID(name.c_str());
			const bool renamed = m_Name.Draw("AnimationGraph.BoneMasks.Name", name, text);
			ImGui::PopID();
			if (renamed && !text.empty())
			{
				Request("renameBoneMask", { { "name", name }, { "newName", text } });
				state.SetBoneMask(text);
			}
		}
	}

	void AnimationBoneMaskView::DrawDeleteQuestion(AnimationGraphEditorState& state, const AnimationGraphData& data)
	{
		if (m_OpenDeleteQuestion)
		{
			ImGui::OpenPopup("##DeleteUsedMask");
			m_OpenDeleteQuestion = false;
		}
		if (!ImGui::BeginPopup("##DeleteUsedMask"))
			return;
		if (data.FindBoneMask(m_DeleteName) < 0)
		{
			// Gone meanwhile (an undo, an agent's edit): nothing to ask about.
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::TextUnformatted(fmt::format("'{}' is named by {} {}:", m_DeleteName, m_DeleteUses.size(), m_DeleteUses.size() == 1 ? "property" : "properties").c_str());
		const AnimationGraphEdit::Reference* required = nullptr;
		constexpr size_t c_ListedUses = 8;
		for (size_t use = 0; use < m_DeleteUses.size(); use++)
		{
			const AnimationGraphEdit::Reference& reference = m_DeleteUses[use];
			if (reference.Required && !required)
				required = &reference;
			if (use < c_ListedUses)
				ImGui::BulletText("%s: %s%s", reference.Owner.c_str(), reference.Property.c_str(), reference.Required ? " (needs a mask)" : "");
		}
		if (m_DeleteUses.size() > c_ListedUses)
			ImGui::TextColored(colors.TextSecondary, "and %zu more", m_DeleteUses.size() - c_ListedUses);
		if (required)
			ImGui::TextColored(colors.Warning, "'%s' needs a bone mask: delete it, or have it name another, first.", required->Owner.c_str());
		ImGui::Separator();
		if (UI::ActionButton("AnimationGraph.BoneMasks.DeleteUsed.Confirm", Icons::Trash2, "Delete and clear its uses",
			"Deletes the mask and clears the properties that name it (one undo step)", UI::ButtonStyle { .Enabled = required == nullptr }))
		{
			Request("setBoneMask", { { "name", m_DeleteName }, { "mask", nullptr }, { "clearUses", true } });
			if (state.GetBoneMask() == m_DeleteName)
				state.SetBoneMask({});
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (UI::ActionButton("AnimationGraph.BoneMasks.DeleteUsed.Cancel", Icons::X, "Keep it", "Keeps the mask"))
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}

	void AnimationBoneMaskView::DrawViewportHint(AnimationBoneMaskPose pose)
	{
		if (!m_ShowInViewport || pose == AnimationBoneMaskPose::Moving)
			return;
		// One short line, so that the joints keep the panel; the rest in its tooltip.
		const bool none = pose == AnimationBoneMaskPose::None;
		const char* hint = none ? "Select an animator to see the mask" : "Still pose: play or preview to see it move";
		const char* details = none ? "The Scene view colors the joints of the selected entity's Animator by their weight in the mask"
			: "While the scene is edited, the Scene view shows the mask on the pose the character stands in (the rest pose, or the first "
			  "frame: the Scene view's Animation menu). Play, or preview the graph from Parameters, to see it on a moving pose";
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		ImGui::TextWrapped("%s %s", Icons::Info, hint);
		ImGui::PopStyleColor();
		UI::ItemProbe::Record("AnimationGraph.BoneMasks.ViewportHint", true, 0, hint);
		if (UI::IsTooltipDue() && ImGui::IsItemHovered())
			ImGui::SetTooltip("%s", details);
	}

	void AnimationBoneMaskView::DrawJoints(const AnimationGraphBoneMask& mask, const Skeleton& skeleton, Scene& scene)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		if (!ImGui::BeginTable("##Joints", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV))
			return;
		ImGui::TableSetupScrollFreeze(0, 1);
		// The names take what the weight, its check box and reset button leave: compact columns (the feather column headed by an
		// icon) keep the names readable in a panel docked beside the Hierarchy.
		const float fontSize = ImGui::GetFontSize();
		ImGui::TableSetupColumn("Joint", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Weight", ImGuiTableColumnFlags_WidthFixed, std::max(ImGui::CalcTextSize("0.000").x + ImGui::GetStyle().FramePadding.x * 2.0f,
			ImGui::CalcTextSize("Weight").x));
		ImGui::TableSetupColumn(Icons::Waves, ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
		ImGui::TableSetupColumn("##Reset", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
		ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
		for (int column = 0; column < 4; column++)
		{
			if (!ImGui::TableSetColumnIndex(column))
				continue;
			ImGui::TableHeader(ImGui::TableGetColumnName(column));
			if (column == 2 && UI::IsTooltipDue() && ImGui::IsItemHovered())
				ImGui::SetTooltip("Feather: the weight interpolated along the chain between the weighted joints around it");
		}
		const PropertyInfo& weightInfo = GetWeightInfo();
		static const PropertyInfo s_Feather = { .Name = "Feather", .Tooltip = "Interpolates the weight along the chain between the weighted joints around it",
			.Type = PropertyType::Bool };
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(m_Rows.size()));
		while (clipper.Step())
		{
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
			{
				const JointRow& joint = m_Rows[static_cast<size_t>(row)];
				const std::string& name = skeleton.GetJointName(joint.Joint);
				const auto entry = std::find_if(mask.Weights.begin(), mask.Weights.end(), [&name](const AnimationGraphBoneMaskWeight& item) { return item.Joint == name; });
				const bool listed = entry != mask.Weights.end();
				const bool feathered = listed && entry->Weight == AnimationGraphBoneMaskWeight::c_Feather;
				const float effective = joint.Joint < m_Weights.size() ? m_Weights[joint.Joint] : mask.DefaultWeight;
				const std::string key = fmt::format("AnimationGraph.BoneMasks.Joint.{}", name);
				ImGui::PushID(row);
				ImGui::TableNextRow();

				ImGui::TableNextColumn();
				// Indented by depth, at most a tenth of the column: deep chains (fingers) keep their names readable.
				const float indent = std::min(static_cast<float>(joint.Depth) * fontSize * 0.5f, ImGui::GetContentRegionAvail().x / 10.0f);
				ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
				// The joint's effective weight as the viewport colors it.
				const float swatch = ImGui::GetFontSize() * 0.6f;
				const ImVec2 cursor = ImGui::GetCursorScreenPos();
				const float top = cursor.y + (ImGui::GetFrameHeight() - swatch) * 0.5f;
				ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(cursor.x, top), ImVec2(cursor.x + swatch, top + swatch), UI::ToColorU32(GetWeightColor(effective)),
					swatch * 0.25f);
				ImGui::Dummy(ImVec2(swatch, ImGui::GetFrameHeight()));
				ImGui::SameLine(0.0f, swatch * 0.4f);
				ImGui::AlignTextToFramePadding();
				ImGui::TextColored(listed ? colors.Text : colors.TextSecondary, "%s", name.c_str());
				UI::ItemProbe::Record(key, true, UI::ToColorU32(GetWeightColor(effective)), fmt::format("{:.3f}", effective));
				if (UI::IsTooltipDue() && ImGui::IsItemHovered())
					ImGui::SetTooltip("%s: weight %.3f%s", name.c_str(), effective, listed ? "" : " (the mask's default)");

				ImGui::TableNextColumn();
				if (feathered)
				{
					ImGui::AlignTextToFramePadding();
					ImGui::TextColored(colors.TextSecondary, "Feathered (%.2f)", effective);
				}
				else
				{
					const std::string valueKey = key + ".Weight";
					PropertyValue value = m_ValueKey == valueKey ? m_Value : PropertyValue(listed ? entry->Weight : mask.DefaultWeight);
					const PropertyEditResult result = DrawPropertyWidget(weightInfo, value, scene, { .ProbeKey = valueKey });
					if (result.Changed && !result.Finished)
					{
						m_ValueKey = valueKey;
						m_Value = value;
					}
					if (result.Finished)
					{
						m_ValueKey.clear();
						const float* weight = std::get_if<float>(&value);
						if (weight && (!listed || *weight != entry->Weight))
							RequestJoint(mask, name, std::clamp(*weight, 0.0f, 1.0f));
					}
				}

				ImGui::TableNextColumn();
				PropertyValue feather = feathered;
				if (DrawPropertyWidget(s_Feather, feather, scene, { .ProbeKey = key + ".Feather" }).Changed)
					RequestJoint(mask, name, std::get<bool>(feather) ? AnimationGraphBoneMaskWeight::c_Feather : effective);

				ImGui::TableNextColumn();
				if (UI::IconButton((key + ".Reset").c_str(), Icons::Undo2, "Gives the joint the mask's default weight again", listed))
					RequestJoint(mask, name, std::nullopt);
				ImGui::PopID();
			}
		}
		ImGui::EndTable();
	}

	void AnimationBoneMaskView::Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene, const Ref<const Skeleton>& skeleton,
		AnimationBoneMaskPose pose)
	{
		ST_PROFILE_FUNCTION();
		if (!document.Data)
			return;
		const AnimationGraphData& data = *document.Data;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		AnimationBoneMaskOverlay& overlay = state.GetBoneMaskOverlay();
		if (data.FindBoneMask(state.GetBoneMask()) < 0)
			state.SetBoneMask(data.BoneMasks.empty() ? std::string() : data.BoneMasks[0].Name);

		DrawMasks(state, document);

		// The skeleton the mask is shown on: chosen here, else the selected animator's.
		if (UI::BeginPropertyTable("##BoneMaskSettings"))
		{
			static const PropertyInfo s_Skeleton = { .Name = "Skeleton", .Tooltip = "The skeleton whose joints the mask lists (masks name joints, so one mask "
				"works on every skeleton with those names)", .Type = PropertyType::Asset, .AssetFilter = AssetType::Skeleton };
			UI::PropertyLabel("Skeleton", s_Skeleton.Tooltip, "AnimationGraph.BoneMasks.Skeleton");
			PropertyValue chosen = state.GetMaskSkeleton();
			// None chosen: the field names the selected animator's skeleton the joints come from.
			std::string used;
			if (!state.GetMaskSkeleton().IsValid() && skeleton)
			{
				const AssetManagerBase* manager = scene.GetAssetManager();
				const std::optional<AssetMetadata> metadata = manager && skeleton->Handle.IsValid() ? manager->GetMetadata(skeleton->Handle) : std::nullopt;
				// The name alone, dimmed (a narrow panel shows little more); the tooltip says it stands in.
				used = metadata && !metadata->Name.empty() ? metadata->Name : std::string("Selected animator's");
			}
			if (DrawPropertyWidget(s_Skeleton, chosen, scene, { .ProbeKey = "AnimationGraph.BoneMasks.Skeleton", .NoneLabel = used }).Changed)
				state.SetMaskSkeleton(std::get<UUID>(chosen));
			const int32_t maskIndex = data.FindBoneMask(state.GetBoneMask());
			if (maskIndex >= 0)
			{
				const AnimationGraphBoneMask& mask = data.BoneMasks[static_cast<size_t>(maskIndex)];
				UI::PropertyLabel("Default weight", "The weight of the joints the mask does not list", "AnimationGraph.BoneMasks.Default");
				const std::string valueKey = "AnimationGraph.BoneMasks.Default";
				PropertyValue value = m_ValueKey == valueKey ? m_Value : PropertyValue(mask.DefaultWeight);
				const PropertyEditResult result = DrawPropertyWidget(GetWeightInfo(), value, scene, { .ProbeKey = valueKey });
				if (result.Changed && !result.Finished)
				{
					m_ValueKey = valueKey;
					m_Value = value;
				}
				if (result.Finished)
				{
					m_ValueKey.clear();
					if (const float* weight = std::get_if<float>(&value); weight && *weight != mask.DefaultWeight)
					{
						AnimationGraphBoneMask changed = mask;
						changed.DefaultWeight = std::clamp(*weight, 0.0f, 1.0f);
						RequestMask(changed);
					}
				}
			}
			UI::EndPropertyTable();
		}

		const int32_t maskIndex = data.FindBoneMask(state.GetBoneMask());
		if (maskIndex < 0)
		{
			overlay.Enabled = false;
			UI::CenteredText("AnimationGraph.BoneMasks.Empty", "No bone mask: the + button makes one", colors.TextSecondary);
		}
		else if (!skeleton)
		{
			overlay.Enabled = false;
			UI::CenteredText("AnimationGraph.BoneMasks.NoSkeleton", "Choose a skeleton (or select an animator) to edit the mask's joints", colors.TextSecondary);
		}
		else
		{
			const AnimationGraphBoneMask& mask = data.BoneMasks[static_cast<size_t>(maskIndex)];
			if (m_RowsSkeleton.lock() != skeleton)
				BuildRows(skeleton);
			if (document.Version != m_WeightsVersion || skeleton != m_WeightsSkeleton.lock() || mask.Name != m_WeightsMask)
			{
				m_Weights = ComputeWeights(mask, *skeleton);
				m_WeightsVersion = document.Version;
				m_WeightsSkeleton = skeleton;
				m_WeightsMask = mask.Name;
				// The viewport looks the weights up by joint name: animators of other skeletons with those names show them too.
				overlay.Mask = mask.Name;
				overlay.DefaultWeight = mask.DefaultWeight;
				overlay.Weights.clear();
				for (uint32_t joint = 0; joint < skeleton->GetJointCount(); joint++)
					overlay.Weights[skeleton->GetJointName(static_cast<JointIndex>(joint))] = m_Weights[joint];
				overlay.Version++;
			}
			overlay.Enabled = m_ShowInViewport;
			DrawViewportHint(pose);
			DrawJoints(mask, *skeleton, scene);
		}

		if (m_Pending)
		{
			PendingEdit pending = std::move(*m_Pending);
			m_Pending.reset();
			if (document.Edit)
				document.Edit(pending.Action, pending.Parameters);
		}
	}

}
