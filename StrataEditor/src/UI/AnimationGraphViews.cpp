// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (control parameter editor with preview values, property grid, compilation log)
#include "UI/AnimationGraphViews.h"

#include "Editor/AnimationGraphMovement.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/ClipAnalysis.h>
#include <Strata/Animation/Graph/ClipNode.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cfloat>

namespace Strata
{

	namespace
	{

		constexpr std::array<GraphParameterType, 6> c_ParameterTypes = { GraphParameterType::Float, GraphParameterType::Bool, GraphParameterType::Trigger,
			GraphParameterType::ID, GraphParameterType::Vector, GraphParameterType::Target };

		// How a parameter's default (and preview value) is edited: through the inspector's widgets for a property of this type.
		const PropertyInfo* GetParameterValueInfo(GraphParameterType type)
		{
			static const PropertyInfo s_Float = { .Name = "Value", .Type = PropertyType::Float };
			static const PropertyInfo s_Bool = { .Name = "Value", .Type = PropertyType::Bool };
			static const PropertyInfo s_ID = { .Name = "Value", .Type = PropertyType::String };
			static const PropertyInfo s_Vector = { .Name = "Value", .Type = PropertyType::Vec3 };
			switch (type)
			{
				case GraphParameterType::Float: return &s_Float;
				case GraphParameterType::Bool: return &s_Bool;
				case GraphParameterType::ID: return &s_ID;
				case GraphParameterType::Vector: return &s_Vector;
				case GraphParameterType::Trigger:
				case GraphParameterType::Target: return nullptr;
			}
			return nullptr;
		}

		const char* GetFillLabel(GraphParameterFill fill)
		{
			switch (fill)
			{
				case GraphParameterFill::None: return "The Game";
				case GraphParameterFill::ForwardSpeed: return "Forward Speed";
				case GraphParameterFill::SidewaysSpeed: return "Side Speed";
				case GraphParameterFill::Speed: return "Speed Any Way";
			}
			return "The Game";
		}

		PropertyValue GetParameterDefault(const AnimationGraphParameter& parameter)
		{
			switch (parameter.Type)
			{
				case GraphParameterType::Float: return parameter.DefaultFloat;
				case GraphParameterType::Bool: return parameter.DefaultBool;
				case GraphParameterType::ID: return parameter.DefaultID;
				case GraphParameterType::Vector: return parameter.DefaultVector;
				case GraphParameterType::Trigger:
				case GraphParameterType::Target: break;
			}
			return false;
		}

		void SetParameterDefault(AnimationGraphParameter& parameter, const PropertyValue& value)
		{
			if (const float* number = std::get_if<float>(&value))
				parameter.DefaultFloat = *number;
			else if (const bool* flag = std::get_if<bool>(&value))
				parameter.DefaultBool = *flag;
			else if (const std::string* text = std::get_if<std::string>(&value))
				parameter.DefaultID = *text;
			else if (const glm::vec3* vector = std::get_if<glm::vec3>(&value))
				parameter.DefaultVector = *vector;
		}

		// A parameter as documents (and animgraph.setParameters) write it.
		nlohmann::json ParameterToJson(const AnimationGraphParameter& parameter)
		{
			nlohmann::json item = { { "Name", parameter.Name }, { "Type", GraphParameterTypeToString(parameter.Type) }, { "Group", parameter.Group } };
			if (parameter.Fill != GraphParameterFill::None)
				item["Fill"] = GraphParameterFillToString(parameter.Fill);
			switch (parameter.Type)
			{
				case GraphParameterType::Float: item["Default"] = FloatToJson(parameter.DefaultFloat); break;
				case GraphParameterType::Bool: item["Default"] = parameter.DefaultBool; break;
				case GraphParameterType::ID: item["Default"] = parameter.DefaultID; break;
				case GraphParameterType::Vector:
					item["Default"] = nlohmann::json::array({ FloatToJson(parameter.DefaultVector.x), FloatToJson(parameter.DefaultVector.y), FloatToJson(parameter.DefaultVector.z) });
					break;
				case GraphParameterType::Trigger:
				case GraphParameterType::Target: break;
			}
			return item;
		}

		PropertyValue PreviewToValue(const AnimationGraphPreviewValue& preview)
		{
			switch (preview.Type)
			{
				case GraphParameterType::Float: return preview.Float;
				case GraphParameterType::Bool: return preview.Bool;
				case GraphParameterType::ID: return preview.ID;
				case GraphParameterType::Vector:
				case GraphParameterType::Target: return preview.Vector;
				case GraphParameterType::Trigger: break;
			}
			return preview.Bool;
		}

		void ValueToPreview(const PropertyValue& value, AnimationGraphPreviewValue& preview)
		{
			if (const float* number = std::get_if<float>(&value))
				preview.Float = *number;
			else if (const bool* flag = std::get_if<bool>(&value))
				preview.Bool = *flag;
			else if (const std::string* text = std::get_if<std::string>(&value))
				preview.ID = *text;
			else if (const glm::vec3* vector = std::get_if<glm::vec3>(&value))
				preview.Vector = *vector;
		}

		const char* GetLabel(const PropertyInfo& info)
		{
			return info.DisplayName.empty() ? info.Name.c_str() : info.DisplayName.c_str();
		}

		// A list's items as documents write them: per item an object of its fields.
		nlohmann::json ListToJson(const AnimationNodeListDescriptor& list, const AnimationGraphList& values)
		{
			nlohmann::json items = nlohmann::json::array();
			for (const std::vector<PropertyValue>& item : values.Items)
			{
				nlohmann::json object = nlohmann::json::object();
				for (size_t field = 0; field < list.Fields.size() && field < item.size(); field++)
					object[list.Fields[field].Info.Name] = PropertyValueToJson(list.Fields[field].Info, item[field]);
				items.push_back(std::move(object));
			}
			return items;
		}

	}

	//////////////////////////////////////////////////////////////////////////
	// Parameters
	//////////////////////////////////////////////////////////////////////////

	void AnimationGraphParametersView::Request(std::vector<AnimationGraphParameter> parameters, nlohmann::json options)
	{
		nlohmann::json list = nlohmann::json::array();
		for (const AnimationGraphParameter& parameter : parameters)
			list.push_back(ParameterToJson(parameter));
		if (m_Pending)
			return;
		nlohmann::json request = options.is_object() ? std::move(options) : nlohmann::json::object();
		request["parameters"] = std::move(list);
		m_Pending = std::move(request);
	}

	void AnimationGraphParametersView::DrawDeleteQuestion(const AnimationGraphData& data)
	{
		if (m_OpenDeleteQuestion)
		{
			ImGui::OpenPopup("##DeleteUsedParameter");
			m_OpenDeleteQuestion = false;
		}
		if (!ImGui::BeginPopup("##DeleteUsedParameter"))
			return;
		const int32_t index = data.FindParameter(m_DeleteName);
		if (index < 0)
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
				ImGui::BulletText("%s: %s%s", reference.Owner.c_str(), reference.Property.c_str(), reference.Required ? " (needs a parameter)" : "");
		}
		if (m_DeleteUses.size() > c_ListedUses)
			ImGui::TextColored(colors.TextSecondary, "and %zu more", m_DeleteUses.size() - c_ListedUses);
		if (required)
			ImGui::TextColored(colors.Warning, "'%s' needs a parameter: delete it, or have it name another, first.", required->Owner.c_str());
		ImGui::Separator();
		if (UI::ActionButton("AnimationGraph.Parameters.DeleteUsed.Confirm", Icons::Trash2, "Delete and clear its uses",
			"Deletes the parameter and clears the properties that name it (one undo step)", UI::ButtonStyle { .Enabled = required == nullptr }))
		{
			std::vector<AnimationGraphParameter> parameters = data.Parameters;
			parameters.erase(parameters.begin() + index);
			Request(std::move(parameters), { { "clearUses", true } });
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (UI::ActionButton("AnimationGraph.Parameters.DeleteUsed.Cancel", Icons::X, "Keep it", "Keeps the parameter"))
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}

	void AnimationGraphParametersView::DrawFill(const AnimationGraphData& data, size_t row, const std::string& key)
	{
		const AnimationGraphParameter& parameter = data.Parameters[row];
		if (parameter.Type != GraphParameterType::Float)
		{
			ImGui::TextDisabled("The Game");
			return;
		}
		ImGui::SetNextItemWidth(-FLT_MIN);
		const bool open = ImGui::BeginCombo("##Fill", GetFillLabel(parameter.Fill));
		UI::ItemProbe::Record(key);
		if (open)
		{
			for (const GraphParameterFill fill : { GraphParameterFill::None, GraphParameterFill::ForwardSpeed, GraphParameterFill::SidewaysSpeed, GraphParameterFill::Speed })
			{
				if (ImGui::Selectable(GetFillLabel(fill), fill == parameter.Fill) && fill != parameter.Fill)
				{
					std::vector<AnimationGraphParameter> parameters = data.Parameters;
					parameters[row].Fill = fill;
					Request(std::move(parameters));
				}
				UI::ItemProbe::Record(fmt::format("{}.{}", key, GraphParameterFillToString(fill)));
			}
			ImGui::EndCombo();
		}
		else
		{
			UI::ItemTooltip("Where its value comes from: the game, or how the character moves over the ground until the game sets it, in "
				"metres per second (to its right and ahead above 0, to its left and back below). The preview uses the value in the Preview column");
		}
	}

	void AnimationGraphParametersView::Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene)
	{
		ST_PROFILE_FUNCTION();
		if (!document.Data)
			return;
		const AnimationGraphData& data = *document.Data;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		if (document.Version != m_SyncedVersion)
		{
			state.SyncPreviewValues(data);
			m_SyncedVersion = document.Version;
		}

		if (UI::ActionButton("AnimationGraph.Parameters.Add", Icons::Plus, "Add", "Adds a parameter, the values games set (IAnimatorControl and scripts)"))
			ImGui::OpenPopup("##AddParameter");
		if (ImGui::BeginPopup("##AddParameter"))
		{
			for (const GraphParameterType type : c_ParameterTypes)
			{
				const char* name = GraphParameterTypeToString(type);
				if (ImGui::MenuItem(name))
				{
					// Names are unique: "Parameter", "Parameter2"...
					std::string unique = "Parameter";
					for (uint32_t number = 2; data.FindParameter(unique) >= 0; number++)
						unique = fmt::format("Parameter{}", number);
					std::vector<AnimationGraphParameter> parameters = data.Parameters;
					AnimationGraphParameter parameter;
					parameter.Name = unique;
					parameter.Type = type;
					parameters.push_back(std::move(parameter));
					Request(std::move(parameters));
				}
				UI::ItemProbe::Record(fmt::format("AnimationGraph.Parameters.Add.{}", name));
			}
			ImGui::EndPopup();
		}
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.TextSecondary, data.Parameters.size() == 1 ? "%zu parameter" : "%zu parameters", data.Parameters.size());
		UI::ItemTooltip("The values in the Preview column are the editor's: the game and the graph's file never see them");

		// In a narrow dock the table scrolls sideways beside the names instead of squeezing its columns; the preview values, which
		// one drags while looking at the character, come first.
		const float readableWidth = ImGui::GetFontSize() * 50.0f;
		const bool narrow = ImGui::GetContentRegionAvail().x < readableWidth;
		const ImGuiTableFlags tableFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV
			| (narrow ? ImGuiTableFlags_ScrollX : ImGuiTableFlags_None);
		if (data.Parameters.empty())
		{
			UI::CenteredText("AnimationGraph.Parameters.Empty", "No parameters: Add makes one", colors.TextSecondary);
		}
		else if (ImGui::BeginTable("##Parameters", 7, tableFlags, ImVec2(0.0f, 0.0f), narrow ? readableWidth : 0.0f))
		{
			ImGui::TableSetupScrollFreeze(narrow ? 1 : 0, 1);
			ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
			ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch, 2.0f);
			ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 1.3f);
			ImGui::TableSetupColumn("Default", ImGuiTableColumnFlags_WidthStretch, 2.0f);
			ImGui::TableSetupColumn("Follows", ImGuiTableColumnFlags_WidthStretch, 2.4f);
			ImGui::TableSetupColumn("Group", ImGuiTableColumnFlags_WidthStretch, 1.2f);
			ImGui::TableSetupColumn("##Delete", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
			ImGui::TableHeadersRow();
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(data.Parameters.size()));
			while (clipper.Step())
			{
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
				{
					const AnimationGraphParameter& parameter = data.Parameters[static_cast<size_t>(row)];
					const std::string key = fmt::format("AnimationGraph.Parameters.{}", parameter.Name);
					ImGui::PushID(row);
					ImGui::TableNextRow();

					ImGui::TableNextColumn();
					std::string text;
					if (m_Text.Draw((key + ".Name").c_str(), parameter.Name, text))
					{
						std::vector<AnimationGraphParameter> parameters = data.Parameters;
						parameters[static_cast<size_t>(row)].Name = text;
						// The properties that name it follow it (Esoterica renames a control parameter's references).
						Request(std::move(parameters), { { "renamed", { { parameter.Name, text } } } });
					}

					ImGui::TableNextColumn();
					if (AnimationGraphPreviewValue* preview = state.FindPreviewValue(parameter.Name))
					{
						if (preview->Type == GraphParameterType::Trigger)
						{
							// Set until the preview consumes it, as a game's trigger.
							if (UI::ActionButton((key + ".Preview").c_str(), Icons::Zap, preview->Bool ? "Set" : "Fire", "Sets the trigger for the preview"))
							{
								preview->Bool = true;
								state.MarkPreviewChanged();
							}
						}
						else if (const PropertyInfo* info = GetParameterValueInfo(preview->Type == GraphParameterType::Target ? GraphParameterType::Vector : preview->Type))
						{
							PropertyValue value = PreviewToValue(*preview);
							// Its own id: the default above is drawn by the same widget, for a property of the same name.
							ImGui::PushID("Preview");
							const bool changed = DrawPropertyWidget(*info, value, scene, { .ProbeKey = key + ".Preview" }).Changed;
							ImGui::PopID();
							if (changed)
							{
								ValueToPreview(value, *preview);
								state.MarkPreviewChanged();
							}
						}
					}

					ImGui::TableNextColumn();
					ImGui::SetNextItemWidth(-FLT_MIN);
					if (ImGui::BeginCombo("##Type", GraphParameterTypeToString(parameter.Type)))
					{
						for (const GraphParameterType type : c_ParameterTypes)
						{
							if (ImGui::Selectable(GraphParameterTypeToString(type), type == parameter.Type) && type != parameter.Type)
							{
								std::vector<AnimationGraphParameter> parameters = data.Parameters;
								AnimationGraphParameter& changed = parameters[static_cast<size_t>(row)];
								changed = AnimationGraphParameter { changed.Name, type, 0.0f, false, {}, glm::vec3(0.0f), changed.Group, type == GraphParameterType::Float ? changed.Fill : GraphParameterFill::None };
								Request(std::move(parameters));
							}
						}
						ImGui::EndCombo();
					}
					UI::ItemProbe::Record(key + ".Type");

					ImGui::TableNextColumn();
					if (const PropertyInfo* info = GetParameterValueInfo(parameter.Type))
					{
						const std::string valueKey = key + ".Default";
						PropertyValue value = m_ValueKey == valueKey ? m_Value : GetParameterDefault(parameter);
						ImGui::PushID("Default");
						const PropertyEditResult result = DrawPropertyWidget(*info, value, scene, { .ProbeKey = valueKey });
						ImGui::PopID();
						if (result.Changed && !result.Finished)
						{
							m_ValueKey = valueKey;
							m_Value = value;
						}
						if (result.Finished)
						{
							m_ValueKey.clear();
							if (value != GetParameterDefault(parameter))
							{
								std::vector<AnimationGraphParameter> parameters = data.Parameters;
								SetParameterDefault(parameters[static_cast<size_t>(row)], value);
								Request(std::move(parameters));
							}
						}
					}
					else
					{
						ImGui::TextDisabled("%s", parameter.Type == GraphParameterType::Trigger ? "cleared" : "none");
					}

					ImGui::TableNextColumn();
					DrawFill(data, static_cast<size_t>(row), key + ".Fill");

					ImGui::TableNextColumn();
					if (m_Text.Draw((key + ".Group").c_str(), parameter.Group, text))
					{
						std::vector<AnimationGraphParameter> parameters = data.Parameters;
						parameters[static_cast<size_t>(row)].Group = text;
						Request(std::move(parameters));
					}

					ImGui::TableNextColumn();
					if (UI::IconButton((key + ".Delete").c_str(), Icons::Trash2, "Deletes the parameter (asks first when properties name it)"))
					{
						// Asked only on a click: the uses are looked up then, never per frame.
						std::vector<AnimationGraphEdit::Reference> uses = document.Registry
							? AnimationGraphEdit::FindReferences(data, *document.Registry, AnimationPropertyRole::Parameter, parameter.Name)
							: std::vector<AnimationGraphEdit::Reference>();
						if (uses.empty())
						{
							std::vector<AnimationGraphParameter> parameters = data.Parameters;
							parameters.erase(parameters.begin() + row);
							Request(std::move(parameters));
						}
						else
						{
							m_DeleteName = parameter.Name;
							m_DeleteUses = std::move(uses);
							m_OpenDeleteQuestion = true;
						}
					}
					ImGui::PopID();
				}
			}
			ImGui::EndTable();
		}
		DrawDeleteQuestion(data);

		if (m_Pending)
		{
			const nlohmann::json parameters = std::move(*m_Pending);
			m_Pending.reset();
			if (document.Edit)
				document.Edit("setParameters", parameters);
		}
	}

	//////////////////////////////////////////////////////////////////////////
	// Properties
	//////////////////////////////////////////////////////////////////////////

	void AnimationGraphPropertiesView::Request(std::string action, nlohmann::json parameters)
	{
		if (!m_Pending)
			m_Pending = PendingEdit { std::move(action), std::move(parameters) };
	}

	std::span<const AssetType> AnimationGraphPropertiesView::FindAcceptedAssetTypes(const AnimationNodeRegistry& registry, AssetType filter)
	{
		for (const AcceptedAssetTypes& accepted : m_AcceptedAssetTypes)
		{
			if (accepted.Registry == &registry && accepted.Filter == filter)
				return accepted.Types;
		}
		m_AcceptedAssetTypes.push_back(AcceptedAssetTypes { &registry, filter, registry.GetAcceptedAssetTypes(filter) });
		return m_AcceptedAssetTypes.back().Types;
	}

	void AnimationGraphPropertiesView::DrawPropertyRows(std::string_view key, std::span<const AnimationNodePropertyDescriptor> properties,
		std::span<const PropertyValue> values, const AnimationGraphData& data, const AnimationNodeRegistry& registry, Scene& scene,
		const std::function<void(nlohmann::json)>& commit)
	{
		if (properties.empty() || !UI::BeginPropertyTable(fmt::format("##{}", key).c_str()))
			return;
		const AnimationNodePropertyView view { properties, values };
		for (size_t index = 0; index < properties.size() && index < values.size(); index++)
		{
			const AnimationNodePropertyDescriptor& property = properties[index];
			const PropertyInfo& info = property.Info;
			const std::string probe = fmt::format("{}.{}", key, info.Name);
			const std::string reason = property.InactiveReason ? property.InactiveReason(view) : std::string();
			UI::PropertyLabel(GetLabel(info), info.Tooltip, probe, { .InactiveReason = reason });
			ImGui::PushID(static_cast<int>(index));
			const std::string* text = std::get_if<std::string>(&values[index]);
			if ((property.Role == AnimationPropertyRole::Parameter || property.Role == AnimationPropertyRole::BoneMask) && text)
			{
				// What the document names: a parameter of the types the property takes, or a bone mask.
				ImGui::SetNextItemWidth(-FLT_MIN);
				if (ImGui::BeginCombo("##Value", text->empty() ? "None" : text->c_str()))
				{
					if (property.AllowEmpty && ImGui::Selectable("None", text->empty()) && !text->empty())
						commit({ { info.Name, "" } });
					if (property.Role == AnimationPropertyRole::Parameter)
					{
						for (const AnimationGraphParameter& parameter : data.Parameters)
						{
							if ((property.ParameterTypes & GraphParameterTypeBit(parameter.Type)) == 0)
								continue;
							if (ImGui::Selectable(parameter.Name.c_str(), parameter.Name == *text) && parameter.Name != *text)
								commit({ { info.Name, parameter.Name } });
						}
					}
					else
					{
						for (const AnimationGraphBoneMask& mask : data.BoneMasks)
						{
							if (ImGui::Selectable(mask.Name.c_str(), mask.Name == *text) && mask.Name != *text)
								commit({ { info.Name, mask.Name } });
						}
					}
					ImGui::EndCombo();
				}
				UI::ItemProbe::Record(probe);
			}
			else if (property.Role == AnimationPropertyRole::Joint && text && m_Skeleton)
			{
				// A joint of the skeleton shown (a name it lacks can still be typed: masks and graphs name joints, so one graph
				// serves every skeleton with those names).
				std::string joint;
				if (UI::NameCombo(probe.c_str(), *text, m_Skeleton->GetJointNames(), joint, property.AllowEmpty,
					"Not a joint of this skeleton: an animator whose skeleton lacks it reports it when the graph binds"))
					commit({ { info.Name, joint } });
			}
			else if (text && info.Type == PropertyType::String && !HasFlag(info.Flags, PropertyFlags::MultiLine))
			{
				// Joints (no skeleton to pick from), event ids and names: committed when the field is left.
				std::string changed;
				if (m_Text.Draw(probe.c_str(), *text, changed))
					commit({ { info.Name, changed } });
			}
			else
			{
				PropertyValue value = m_ValueKey == probe ? m_Value : values[index];
				const std::span<const AssetType> accepted = info.Type == PropertyType::Asset ? FindAcceptedAssetTypes(registry, info.AssetFilter)
					: std::span<const AssetType>();
				const PropertyEditResult result = DrawPropertyWidget(info, value, scene, { .DefaultValue = &property.Default, .ProbeKey = probe, .AcceptedAssetTypes = accepted });
				if (result.Changed && !result.Finished)
				{
					m_ValueKey = probe;
					m_Value = value;
				}
				if (result.Finished)
				{
					m_ValueKey.clear();
					if (value != values[index])
						commit({ { info.Name, PropertyValueToJson(info, value) } });
				}
			}
			ImGui::PopID();
		}
		UI::EndPropertyTable();
	}

	void AnimationGraphPropertiesView::DrawLists(std::string_view key, std::span<const AnimationNodeListDescriptor> lists, std::span<const AnimationGraphList> values,
		const AnimationGraphData& data, const AnimationNodeRegistry& registry, Scene& scene, const std::function<void(nlohmann::json)>& commit)
	{
		for (size_t list = 0; list < lists.size() && list < values.size(); list++)
		{
			const AnimationNodeListDescriptor& descriptor = lists[list];
			const AnimationGraphList& items = values[list];
			const std::string listKey = fmt::format("{}.{}", key, descriptor.Name);
			const std::string title = descriptor.DisplayName.empty() ? Utils::PascalCaseToDisplayName(descriptor.Name) : descriptor.DisplayName;
			UI::PropertyGroupHeading(fmt::format("{} ({})", title, items.Items.size()), listKey);
			ImGui::PushID(listKey.c_str());
			for (size_t item = 0; item < items.Items.size(); item++)
			{
				ImGui::PushID(static_cast<int>(item));
				const std::string itemKey = fmt::format("{}.{}", listKey, item);
				if (UI::IconButton((itemKey + ".Remove").c_str(), Icons::Trash2, "Removes the item"))
				{
					nlohmann::json array = ListToJson(descriptor, items);
					array.erase(item);
					commit({ { descriptor.Name, std::move(array) } });
				}
				DrawPropertyRows(itemKey, descriptor.Fields, items.Items[item], data, registry, scene, [&](nlohmann::json changed)
				{
					nlohmann::json array = ListToJson(descriptor, items);
					for (const auto& field : changed.items())
						array[item][field.key()] = field.value();
					commit({ { descriptor.Name, std::move(array) } });
				});
				ImGui::PopID();
			}
			const bool canAdd = items.Items.size() < descriptor.MaxItems;
			if (UI::ActionButton((listKey + ".Add").c_str(), Icons::Plus, "Add item", descriptor.Description.c_str(), { .Enabled = canAdd }) && canAdd)
			{
				nlohmann::json array = ListToJson(descriptor, items);
				nlohmann::json object = nlohmann::json::object();
				for (const AnimationNodePropertyDescriptor& field : descriptor.Fields)
					object[field.Info.Name] = PropertyValueToJson(field.Info, field.Default);
				array.push_back(std::move(object));
				commit({ { descriptor.Name, std::move(array) } });
			}
			ImGui::PopID();
		}
	}

	void AnimationGraphPropertiesView::DrawNode(const AnimationGraphDocument& document, const AnimationGraphNode& node, Scene& scene)
	{
		const AnimationGraphData& data = *document.Data;
		const AnimationNodeDescriptor* descriptor = document.Registry->Find(node.Type);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		UI::Heading(descriptor ? descriptor->DisplayName : node.Type, UI::TextSize::Body);
		if (descriptor && !descriptor->Description.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextWrapped("%s", descriptor->Description.c_str());
			ImGui::PopStyleColor();
		}
		const std::string key = fmt::format("AnimationGraph.Properties.{}", node.Id);
		ImGui::TextColored(colors.TextSecondary, "Name");
		std::string name;
		if (m_Text.Draw((key + ".Name").c_str(), node.Name, name))
			Request("setNodeProperties", { { "node", node.Id }, { "name", name } });
		if (!descriptor)
			return;

		auto commit = [this, &node](nlohmann::json properties) { Request("setNodeProperties", { { "node", node.Id }, { "properties", std::move(properties) } }); };
		DrawPropertyRows(key, descriptor->Properties, node.Properties, data, *document.Registry, scene, commit);
		if (node.Type == ClipNode::c_TypeName)
			DrawMatchedSpeed(key, node, scene);
		DrawLists(key, descriptor->Lists, node.Lists, data, *document.Registry, scene, commit);

		if (descriptor->DynamicInputs)
		{
			const AnimationDynamicPins& pins = *descriptor->DynamicInputs;
			UI::PropertyGroupHeading(fmt::format("Inputs ({} to {})", pins.Min, pins.Max), key + ".Inputs");
			ImGui::AlignTextToFramePadding();
			ImGui::Text("%u %s inputs", node.DynamicInputs, pins.Prefix.c_str());
			ImGui::SameLine();
			if (UI::IconButton((key + ".Inputs.Remove").c_str(), Icons::Minus, "Removes the last input", node.DynamicInputs > pins.Min))
				Request("setNodeProperties", { { "node", node.Id }, { "dynamicInputs", node.DynamicInputs - 1 } });
			ImGui::SameLine();
			if (UI::IconButton((key + ".Inputs.Add").c_str(), Icons::Plus, "Adds an input", node.DynamicInputs < pins.Max))
				Request("setNodeProperties", { { "node", node.Id }, { "dynamicInputs", node.DynamicInputs + 1 } });
			if (!pins.Properties.empty())
			{
				for (size_t input = 0; input < node.DynamicInputProperties.size(); input++)
				{
					ImGui::PushID(static_cast<int>(input));
					ImGui::TextColored(colors.TextSecondary, "%s", pins.GetPinName(static_cast<uint32_t>(input)).c_str());
					DrawPropertyRows(fmt::format("{}.{}", key, pins.GetPinName(static_cast<uint32_t>(input))), pins.Properties, node.DynamicInputProperties[input], data,
						*document.Registry, scene,
						[&](nlohmann::json changed)
					{
						// The inputs' properties are written whole: an array of one object per input.
						nlohmann::json inputs = nlohmann::json::array();
						for (size_t other = 0; other < node.DynamicInputProperties.size(); other++)
						{
							nlohmann::json object = nlohmann::json::object();
							for (size_t field = 0; field < pins.Properties.size() && field < node.DynamicInputProperties[other].size(); field++)
								object[pins.Properties[field].Info.Name] = PropertyValueToJson(pins.Properties[field].Info, node.DynamicInputProperties[other][field]);
							if (other == input)
							{
								for (const auto& field : changed.items())
									object[field.key()] = field.value();
							}
							inputs.push_back(std::move(object));
						}
						Request("setNodeProperties", { { "node", node.Id }, { "dynamicInputs", std::move(inputs) } });
					});
					ImGui::PopID();
				}
			}
		}
	}

	void AnimationGraphPropertiesView::DrawMatchedSpeed(const std::string& key, const AnimationGraphNode& node, Scene& scene)
	{
		const float groundSpeed = std::get<float>(node.Properties[ClipNode::c_MatchGroundSpeedProperty]);
		const AssetHandle handle = std::get<UUID>(node.Properties[ClipNode::c_ClipProperty]);
		AssetManagerBase* manager = scene.GetAssetManager();
		if (!(groundSpeed > 0.0f) || !handle.IsValid() || !manager)
			return;
		const Entity character = m_Characters.FindByController(scene, m_Controller);
		const Ref<Skeleton> skeleton = character ? manager->GetAsset<Skeleton>(character.GetComponent<AnimatorComponent>().Skeleton) : nullptr;
		const Skeleton* measured = skeleton ? skeleton.get() : m_Skeleton;
		if (!measured)
			return;
		// Null while it loads.
		Ref<AnimationClip> clip;
		if (manager->GetAssetType(handle) == AssetType::AnimationClipSetup)
		{
			if (const Ref<AnimationClipSetup> setup = manager->GetAsset<AnimationClipSetup>(handle))
				clip = manager->GetAsset<AnimationClip>(setup->GetClip());
		}
		else
		{
			clip = manager->GetAsset<AnimationClip>(handle);
		}
		if (!clip)
			return;
		std::string text = "The clip has no steps to match: it plays at Speed";
		if (const Ref<const ClipFacts> facts = ClipAnalysis::Measure(*clip, *measured))
		{
			const float scale = character ? AnimationMath::GetUniformScale(scene.GetWorldTransform(character)) : 1.0f;
			text = fmt::format("Plays at {:.2f} times the clip's own speed{}", ClipNode::ComputeMatchedSpeed(groundSpeed, facts->GetGroundSpeed(), scale),
				character ? fmt::format(" on the scene's character (scale {:.2f})", scale) : std::string(" on a character of scale 1"));
		}
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		ImGui::TextWrapped("%s", text.c_str());
		ImGui::PopStyleColor();
		UI::ItemProbe::Record(key + ".MatchedSpeed", true, 0, text);
	}

	void AnimationGraphPropertiesView::DrawState(const AnimationGraphDocument& document, const AnimationStateMachine& machine, const AnimationGraphState& state, Scene& scene)
	{
		const AnimationGraphNode* node = document.Data->FindNode(machine.Node);
		const AnimationNodeDescriptor* descriptor = node ? document.Registry->Find(node->Type) : nullptr;
		const std::string key = fmt::format("AnimationGraph.Properties.{}", state.Id);
		UI::Heading("State", UI::TextSize::Body);
		ImGui::TextColored(UI::GetThemeColors().TextSecondary, "Name");
		std::string name;
		if (m_Text.Draw((key + ".Name").c_str(), state.Name, name))
			Request("setNodeProperties", { { "node", state.Id }, { "name", name } });
		const bool entry = machine.EntryState == state.Id;
		if (entry)
			ImGui::TextColored(UI::GetThemeColors().Accent, "%s The machine enters this state first", Icons::Star);
		else if (UI::ActionButton((key + ".Entry").c_str(), Icons::Star, "Make entry state", "The machine enters this state first"))
			Request("setEntryState", { { "state", state.Id } });
		if (!descriptor)
			return;
		auto commit = [this, &state](nlohmann::json properties) { Request("setNodeProperties", { { "node", state.Id }, { "properties", std::move(properties) } }); };
		DrawPropertyRows(key, descriptor->StateProperties, state.Properties, *document.Data, *document.Registry, scene, commit);
		DrawLists(key, descriptor->StateLists, state.Lists, *document.Data, *document.Registry, scene, commit);
	}

	void AnimationGraphPropertiesView::DrawTransition(const AnimationGraphDocument& document, const AnimationStateMachine& machine,
		const AnimationGraphTransition& transition, Scene& scene)
	{
		const AnimationGraphNode* node = document.Data->FindNode(machine.Node);
		const AnimationNodeDescriptor* descriptor = node ? document.Registry->Find(node->Type) : nullptr;
		const std::string key = fmt::format("AnimationGraph.Properties.{}", transition.Id);
		UI::Heading("Transition", UI::TextSize::Body);
		auto stateName = [&machine](std::string_view id) -> std::string
		{
			if (id.empty())
				return "Any state";
			const auto state = std::find_if(machine.States.begin(), machine.States.end(), [id](const AnimationGraphState& item) { return item.Id == id; });
			return state != machine.States.end() ? state->Name : std::string(id);
		};
		if (UI::BeginPropertyTable("##TransitionEnds"))
		{
			UI::PropertyLabel("From", "The state the transition leaves, or any state", key + ".From");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::BeginCombo("##From", stateName(transition.From).c_str()))
			{
				if (ImGui::Selectable("Any state", transition.From.empty()) && !transition.From.empty())
					Request("setTransition", { { "transition", transition.Id }, { "anyState", true } });
				for (const AnimationGraphState& state : machine.States)
				{
					if (ImGui::Selectable(state.Name.c_str(), state.Id == transition.From) && state.Id != transition.From)
						Request("setTransition", { { "transition", transition.Id }, { "from", state.Id } });
				}
				ImGui::EndCombo();
			}
			UI::PropertyLabel("To", "The state the transition goes to", key + ".To");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::BeginCombo("##To", stateName(transition.To).c_str()))
			{
				for (const AnimationGraphState& state : machine.States)
				{
					if (ImGui::Selectable(state.Name.c_str(), state.Id == transition.To) && state.Id != transition.To)
						Request("setTransition", { { "transition", transition.Id }, { "to", state.Id } });
				}
				ImGui::EndCombo();
			}
			UI::EndPropertyTable();
		}
		if (!descriptor)
			return;
		auto commit = [this, &transition](nlohmann::json properties) { Request("setTransition", { { "transition", transition.Id }, { "properties", std::move(properties) } }); };
		DrawPropertyRows(key, descriptor->TransitionProperties, transition.Properties, *document.Data, *document.Registry, scene, commit);
		DrawLists(key, descriptor->TransitionLists, transition.Lists, *document.Data, *document.Registry, scene, commit);
	}

	void AnimationGraphPropertiesView::Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene,
		const Ref<const Skeleton>& skeleton)
	{
		ST_PROFILE_FUNCTION();
		// The skeleton lives for this frame only: the view keeps no asset between frames (the manager may let it go, or a
		// reimport replace it).
		m_Skeleton = skeleton.get();
		m_Controller = state.GetController();
		DrawSelection(state, document, scene);
		m_Skeleton = nullptr;
	}

	void AnimationGraphPropertiesView::DrawSelection(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene)
	{
		if (!document.Data || !document.Registry)
			return;
		const AnimationGraphData& data = *document.Data;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const std::vector<std::string>& selection = state.GetSelection();
		if (selection.empty())
		{
			UI::CenteredText("AnimationGraph.Properties.Empty", "Select a node, state or transition to edit its properties", colors.TextSecondary);
			return;
		}
		if (selection.size() > 1)
		{
			UI::CenteredText("AnimationGraph.Properties.Many", fmt::format("{} items are selected: select one to edit it", selection.size()), colors.TextSecondary);
			return;
		}
		const std::string& id = selection[0];
		if (id == AnimationGraphData::c_ResultNode)
		{
			UI::CenteredText("AnimationGraph.Properties.Result", "The graph's results have no properties: link what they take", colors.TextSecondary);
			return;
		}

		bool drawn = false;
		if (const AnimationGraphNode* node = data.FindNode(id))
		{
			DrawNode(document, *node, scene);
			drawn = true;
		}
		for (size_t machine = 0; machine < data.StateMachines.size() && !drawn; machine++)
		{
			const AnimationStateMachine& states = data.StateMachines[machine];
			for (const AnimationGraphState& item : states.States)
			{
				if (item.Id == id)
				{
					DrawState(document, states, item, scene);
					drawn = true;
				}
			}
			for (const AnimationGraphTransition& item : states.Transitions)
			{
				if (!drawn && item.Id == id)
				{
					DrawTransition(document, states, item, scene);
					drawn = true;
				}
			}
		}
		if (!drawn)
		{
			// A comment: its text and size (the canvas moves it, with the nodes inside, by its title).
			for (const AnimationFlowGraph& graph : data.Graphs)
			{
				for (const AnimationGraphComment& comment : graph.Comments)
				{
					if (comment.Id != id || drawn)
						continue;
					drawn = true;
					UI::Heading("Comment", UI::TextSize::Body);
					if (!UI::BeginPropertyTable("##Comment"))
						continue;
					const std::string key = fmt::format("AnimationGraph.Properties.{}", comment.Id);
					UI::PropertyLabel("Text", "What the comment box says", key + ".Text");
					std::string text;
					if (m_Text.Draw((key + ".Text").c_str(), comment.Text, text, -1.0f, 4))
						Request("setComment", { { "comment", comment.Id }, { "text", text } });
					static const PropertyInfo s_Size = { .Name = "Size", .Tooltip = "The box's width and height on the canvas", .Type = PropertyType::Vec2,
						.Min = 0.0f, .Max = AnimationGraphData::c_MaxCoordinate };
					UI::PropertyLabel("Size", s_Size.Tooltip, key + ".Size");
					const std::string sizeKey = key + ".Size";
					PropertyValue size = m_ValueKey == sizeKey ? m_Value : PropertyValue(comment.Size);
					const PropertyEditResult result = DrawPropertyWidget(s_Size, size, scene, { .ProbeKey = sizeKey });
					if (result.Changed && !result.Finished)
					{
						m_ValueKey = sizeKey;
						m_Value = size;
					}
					if (result.Finished)
					{
						m_ValueKey.clear();
						if (const glm::vec2* value = std::get_if<glm::vec2>(&size); value && *value != comment.Size)
						{
							const glm::vec2 clamped = glm::clamp(*value, glm::vec2(0.0f), glm::vec2(AnimationGraphData::c_MaxCoordinate));
							Request("setComment", { { "comment", comment.Id }, { "size", { clamped.x, clamped.y } } });
						}
					}
					UI::EndPropertyTable();
				}
			}
		}
		if (!drawn)
			UI::CenteredText("AnimationGraph.Properties.Gone", "The selected item is not in the document", colors.TextSecondary);

		if (m_Pending)
		{
			PendingEdit pending = std::move(*m_Pending);
			m_Pending.reset();
			if (document.Edit)
				document.Edit(pending.Action, pending.Parameters);
		}
	}

	//////////////////////////////////////////////////////////////////////////
	// Validation
	//////////////////////////////////////////////////////////////////////////

	void AnimationGraphValidationView::Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document)
	{
		ST_PROFILE_FUNCTION();
		if (!document.Data || !document.Registry)
			return;
		if (document.Version != m_Version || document.Data != m_Data)
		{
			m_Issues = AnimationGraphValidation::Check(*document.Data, *document.Registry, AssetManager::GetActive().get());
			m_Errors = static_cast<uint32_t>(std::count_if(m_Issues.begin(), m_Issues.end(), [](const AnimationGraphIssue& issue) { return issue.Severity == AnimationGraphIssueSeverity::Error; }));
			m_Version = document.Version;
			m_Data = document.Data;
		}
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const size_t warnings = m_Issues.size() - m_Errors;
		if (m_Errors == 0)
			ImGui::TextColored(colors.Success, "%s The graph compiles%s", Icons::CheckCircle, warnings > 0 ? fmt::format(" ({} warnings)", warnings).c_str() : "");
		else
			ImGui::TextColored(colors.Error, "%s %u errors, %zu warnings: the animator plays nothing until they are fixed", Icons::CircleX, m_Errors, warnings);
		UI::ItemProbe::Record("AnimationGraph.Validation.Summary", true, 0, fmt::format("{} {}", m_Errors, warnings));
		ImGui::Separator();

		if (!ImGui::BeginChild("##Issues"))
		{
			ImGui::EndChild();
			return;
		}
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(m_Issues.size()));
		while (clipper.Step())
		{
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
			{
				const AnimationGraphIssue& issue = m_Issues[static_cast<size_t>(row)];
				const bool error = issue.Severity == AnimationGraphIssueSeverity::Error;
				ImGui::PushID(row);
				const std::string text = fmt::format("{} {}{}{}", error ? Icons::CircleX : Icons::TriangleAlert, issue.Path, issue.Path.empty() ? "" : ": ", issue.Message);
				ImGui::PushStyleColor(ImGuiCol_Text, error ? colors.Error : colors.Warning);
				const bool clicked = ImGui::Selectable(text.c_str(), false, issue.Target ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled);
				ImGui::PopStyleColor();
				UI::ItemProbe::Record(fmt::format("AnimationGraph.Issue.{}", row), issue.Target.has_value(), 0, text);
				if (clicked && issue.Target)
					state.Navigate(*issue.Target);
				if (issue.Target && UI::IsTooltipDue())
					UI::Tooltip("Shows it in the graph");
				ImGui::PopID();
			}
		}
		ImGui::EndChild();
	}

}
