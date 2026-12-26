#include "UI/ParticleSystemEditor.h"

#include "Editor/EditorContext.h"
#include "Editor/ParticleSystemEdit.h"
#include "Editor/VFXPreview.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/ParticleModules.h>
#include <Strata/VFX/ParticleSystemAsset.h>
#include <Strata/VFX/ParticleValues.h>
#include <Strata/VFX/VFXComponents.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace Strata
{

	struct ParticleSystemEditor::DrawState
	{
		EditorPanelContext& Panel;
		EditorContext& Context;
		AssetHandle Effect;
		Ref<ParticleSystemAsset> Loaded;
		const ParticleSystemData& Data;
		const ParticleModuleRegistry& Registry;
		std::string_view ProbeKey;
		Scene& EditScene;
	};

	namespace
	{

		constexpr std::array<const char*, 4> c_ValueModeNames = { "Constant", "Random Between Two Numbers", "Curve", "Random Between Two Curves" };
		constexpr std::array<const char*, 4> c_ColorModeNames = { "Color", "Gradient Over Life", "Random From Gradient", "Temperature" };
		// The probe keys of the modes' menu items ("<field>.Mode.Curve").
		constexpr std::array<const char*, 4> c_ValueModeKeys = { "Constant", "Range", "Curve", "CurveRange" };
		// Stops a temperature becomes when it turns into a gradient.
		constexpr size_t c_TemperatureStops = 8;
		constexpr std::array<const char*, 4> c_ColorModeKeys = { "Color", "Gradient", "RandomFromGradient", "Temperature" };

		const ParticleModuleData* FindModule(const ParticleEmitterData& emitter, std::string_view type)
		{
			if (type == "Simulation")
				return &emitter.Simulation;
			if (type == "Renderer")
				return &emitter.Renderer;
			return emitter.FindModule(type);
		}

		ParticleModuleData* FindModule(ParticleEmitterData& emitter, std::string_view type)
		{
			return const_cast<ParticleModuleData*>(FindModule(std::as_const(emitter), type));
		}

		template<typename Data, typename Value = std::conditional_t<std::is_const_v<Data>, const ParticleFieldValue, ParticleFieldValue>>
		Value* FindFieldValue(Data& data, size_t emitterIndex, std::string_view module, uint32_t field, int32_t item, uint32_t itemField)
		{
			if (emitterIndex >= data.Emitters.size())
				return nullptr;
			auto* found = FindModule(data.Emitters[emitterIndex], module);
			if (!found || field >= found->Fields.size())
				return nullptr;
			Value* value = &found->Fields[field];
			if (item < 0)
				return value;
			auto* items = std::get_if<std::vector<ParticleListItem>>(value);
			if (!items || static_cast<size_t>(item) >= items->size() || itemField >= (*items)[static_cast<size_t>(item)].Fields.size())
				return nullptr;
			return &(*items)[static_cast<size_t>(item)].Fields[itemField];
		}

		// A number with its unit as summaries say it: "40/s", "2 m", "0.6 m/s squared" with its superscript, "30" with a degree sign.
		std::string FormatNumber(float value, std::string_view unit)
		{
			if (unit.empty())
				return fmt::format("{:g}", value);
			if (unit == "1/s" || unit == "1/m")
				return fmt::format("{:g}{}", value, unit.substr(1));
			if (unit == "deg")
				return fmt::format("{:g}\xc2\xb0", value);
			if (unit == "deg/s")
				return fmt::format("{:g}\xc2\xb0/s", value);
			if (unit == "m/s^2")
				return fmt::format("{:g} m/s\xc2\xb2", value);
			return fmt::format("{:g} {}", value, unit);
		}

		// "entry" for "Entries", "burst" for "Bursts": what one item of a list is called.
		std::string Singular(std::string plural)
		{
			if (plural.size() > 3 && plural.ends_with("ies"))
				return plural.substr(0, plural.size() - 3) + "y";
			if (plural.size() > 1 && plural.ends_with("s"))
				plural.pop_back();
			return plural;
		}

		std::string ToLowerWords(std::string text)
		{
			for (char& character : text)
				character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
			return text;
		}

		// A field's value in a few characters, for its module's summary ("40/s", "0.5 to 2 s", "curve", "2 bursts").
		std::string Summarize(const ParticleFieldDescriptor& field, const ParticleFieldValue& value)
		{
			if (const int64_t* number = std::get_if<int64_t>(&value))
				return FormatNumber(static_cast<float>(*number), field.Unit);
			if (const float* number = std::get_if<float>(&value))
				return FormatNumber(*number, field.Unit);
			if (const std::string* text = std::get_if<std::string>(&value))
				return text->empty() ? "none" : Utils::PascalCaseToDisplayName(*text);
			if (const ParticleValue* number = std::get_if<ParticleValue>(&value))
			{
				switch (number->Mode)
				{
					case ParticleValueMode::Constant:   return FormatNumber(number->Min, field.Unit);
					case ParticleValueMode::Range:      return fmt::format("{:g} to {}", number->Min, FormatNumber(number->Max, field.Unit));
					case ParticleValueMode::Curve:      return "curve";
					case ParticleValueMode::CurveRange: return "two curves";
				}
			}
			if (const ParticleColorValue* color = std::get_if<ParticleColorValue>(&value))
			{
				switch (color->Mode)
				{
					case ParticleColorMode::Color:              return "color";
					case ParticleColorMode::Gradient:           return "gradient";
					case ParticleColorMode::RandomFromGradient: return "random from gradient";
					case ParticleColorMode::Temperature:        return "temperature";
				}
			}
			if (const auto* items = std::get_if<std::vector<ParticleListItem>>(&value))
			{
				const std::string name = ToLowerWords(Utils::PascalCaseToDisplayName(field.Name));
				return fmt::format("{} {}", items->size(), items->size() == 1 ? Singular(name) : name);
			}
			return {};
		}

		// A number that is zero or a list that is empty says nothing in a summary ("Rate Over Distance 0/m", "0 bursts"), as a
		// switch that is off.
		bool IsZero(const ParticleFieldValue& value)
		{
			if (const auto* items = std::get_if<std::vector<ParticleListItem>>(&value))
				return items->empty();
			if (const int64_t* number = std::get_if<int64_t>(&value))
				return *number == 0;
			if (const float* number = std::get_if<float>(&value))
				return *number == 0.0f;
			if (const ParticleValue* number = std::get_if<ParticleValue>(&value))
				return (number->Mode == ParticleValueMode::Constant || number->Mode == ParticleValueMode::Range) && number->Min == 0.0f
					&& (number->Mode == ParticleValueMode::Constant || number->Max == 0.0f);
			return false;
		}

		// The first two values a summary can say in a few words ("Rate 40/s, 2 bursts", "Cone, Emit From Base"): a list or the
		// first field's choice says itself, others follow their field's name; switches say only themselves when on, and zero
		// numbers and empty lists say nothing.
		std::string SummarizeModule(const ParticleModuleDescriptor& descriptor, const ParticleModuleData& module)
		{
			if (!descriptor.Section && !module.Enabled)
				return "off";
			std::string summary;
			uint32_t shown = 0;
			for (size_t i = 0; i < descriptor.Fields.size() && i < module.Fields.size() && shown < 2; ++i)
			{
				const ParticleFieldDescriptor& field = descriptor.Fields[i];
				if (field.Type == ParticleFieldType::Vector2 || field.Type == ParticleFieldType::Vector3 || field.Type == ParticleFieldType::Asset)
					continue;
				const std::string name = Utils::PascalCaseToDisplayName(field.Name);
				std::string text;
				if (const bool* flag = std::get_if<bool>(&module.Fields[i]))
				{
					if (!*flag)
						continue;
					text = name;
				}
				else if (IsZero(module.Fields[i]))
					continue;
				else if (field.Type == ParticleFieldType::List || (field.Type == ParticleFieldType::Enum && shown == 0))
					text = Summarize(field, module.Fields[i]);
				else
				{
					const std::string value = Summarize(field, module.Fields[i]);
					text = value.empty() ? std::string() : fmt::format("{} {}", name, value);
				}
				if (text.empty())
					continue;
				summary += fmt::format("{}{}", shown > 0 ? ", " : "", text);
				++shown;
			}
			return summary;
		}

		// A temperature's display color: its blackbody color at full brightness (the brightest channel 1).
		glm::vec3 GetTemperatureColor(float kelvin)
		{
			const glm::vec3 color = BlackbodyColor(kelvin);
			const float peak = std::max({ color.r, color.g, color.b, 1.0e-6f });
			return color / peak;
		}

		// How long an effect's cycle is (its longest looping emitter's duration), 0 when nothing loops: the preview's status
		// shows the time within it.
		double GetCycleSeconds(const ParticleSystemAsset& asset)
		{
			double cycle = 0.0;
			for (const ParticleEmitterSpawn& spawn : asset.GetEmitterSpawns())
			{
				if (spawn.Enabled && !spawn.Child && spawn.Looping && spawn.Speed > 0.0f)
					cycle = std::max(cycle, static_cast<double>(spawn.Duration) / static_cast<double>(spawn.Speed));
			}
			return cycle;
		}

		// A value moved to another mode, keeping what it says where it can (a constant becomes a flat curve).
		ParticleValue ConvertValue(const ParticleValue& value, ParticleValueMode mode)
		{
			if (value.Mode == mode)
				return value;
			ParticleValue converted = value;
			converted.Mode = mode;
			const bool fromCurve = value.Mode == ParticleValueMode::Curve || value.Mode == ParticleValueMode::CurveRange;
			const float representative = fromCurve ? (value.Curve.HasPoints() ? value.Curve.Evaluate(0.0f) : 0.0f) : value.Min;
			switch (mode)
			{
				case ParticleValueMode::Constant:
					converted.Min = representative;
					converted.Max = representative;
					break;
				case ParticleValueMode::Range:
					converted.Min = fromCurve ? representative : value.Min;
					converted.Max = fromCurve ? representative : (value.Mode == ParticleValueMode::Range ? value.Max : value.Min);
					break;
				case ParticleValueMode::Curve:
				case ParticleValueMode::CurveRange:
					if (!fromCurve)
					{
						const std::array<glm::vec2, 2> points = { glm::vec2(0.0f, representative), glm::vec2(1.0f, value.Mode == ParticleValueMode::Range ? value.Max : representative) };
						converted.Curve = FloatCurve::Linear(points);
					}
					if (mode == ParticleValueMode::CurveRange && value.Mode != ParticleValueMode::CurveRange)
						converted.CurveMax = converted.Curve;
					break;
			}
			return converted;
		}

		ParticleColorValue ConvertColor(const ParticleColorValue& value, ParticleColorMode mode)
		{
			if (value.Mode == mode)
				return value;
			ParticleColorValue converted = value;
			converted.Mode = mode;
			const bool fromGradient = value.Mode == ParticleColorMode::Gradient || value.Mode == ParticleColorMode::RandomFromGradient;
			const bool toGradient = mode == ParticleColorMode::Gradient || mode == ParticleColorMode::RandomFromGradient;
			if (value.Mode == ParticleColorMode::Color && toGradient)
			{
				// The color becomes the gradient; the tint (Color multiplies the others) goes back to its default, white.
				converted.Gradient = ColorGradient::Constant(value.Color);
				converted.Color = ParticleColorValue().Color;
			}
			else if (fromGradient && mode == ParticleColorMode::Color)
			{
				converted.Color = value.Color * value.Gradient.Evaluate(0.0f);
			}
			else if (value.Mode == ParticleColorMode::Temperature && toGradient)
			{
				// The blackbody colors the temperature goes through become the gradient's stops, as the bake samples them:
				// a range from its low to its high end, a curve over its parameter (a curve range's lower curve).
				const ParticleValue& temperature = value.Temperature;
				std::vector<ColorGradient::ColorStop> stops(c_TemperatureStops);
				for (size_t i = 0; i < stops.size(); ++i)
				{
					const float position = static_cast<float>(i) / static_cast<float>(stops.size() - 1);
					float kelvin = temperature.Min;
					if (temperature.Mode == ParticleValueMode::Range)
						kelvin = temperature.Min + (temperature.Max - temperature.Min) * position;
					else if ((temperature.Mode == ParticleValueMode::Curve || temperature.Mode == ParticleValueMode::CurveRange) && temperature.Curve.HasPoints())
						kelvin = temperature.Curve.Evaluate(position);
					stops[i] = { position, BlackbodyColor(kelvin) };
				}
				converted.Gradient.SetColorStops(std::move(stops));
			}
			else if (value.Mode == ParticleColorMode::Temperature && mode == ParticleColorMode::Color)
			{
				const ParticleValue& temperature = value.Temperature;
				const bool curve = temperature.Mode == ParticleValueMode::Curve || temperature.Mode == ParticleValueMode::CurveRange;
				const float kelvin = curve && temperature.Curve.HasPoints() ? temperature.Curve.Evaluate(0.0f) : temperature.Min;
				converted.Color = value.Color * glm::vec4(BlackbodyColor(kelvin), 1.0f);
			}
			return converted;
		}

		// "Color over Life" for "ColorOverLife"; the type itself when no descriptor names it.
		std::string GetModuleDisplayName(const ParticleModuleRegistry& registry, const std::string& type)
		{
			const ParticleModuleDescriptor* descriptor = registry.Find(type);
			return descriptor ? descriptor->DisplayName : type;
		}

		PropertyInfo MakeInfo(std::string name, PropertyType type, float min, float max, std::string tooltip)
		{
			PropertyInfo info;
			info.Name = std::move(name);
			info.DisplayName = info.Name;
			info.Tooltip = std::move(tooltip);
			info.Type = type;
			info.Min = min;
			info.Max = max;
			return info;
		}

		std::string UniqueParameterName(const ParticleSystemData& data)
		{
			for (uint32_t i = 1;; ++i)
			{
				std::string name = fmt::format("Parameter{}", i);
				if (std::none_of(data.Parameters.begin(), data.Parameters.end(), [&](const ParticleParameter& parameter) { return parameter.Name == name; }))
					return name;
			}
		}

	}

	void ParticleSystemEditor::CommitPending(EditorContext& context)
	{
		if (!m_Pending)
			return;
		const PendingPreview pending = *m_Pending;
		m_Pending.reset();
		EditorAssetManager* assets = context.GetAssetManager();
		const Ref<ParticleSystemAsset> loaded = assets ? assets->PeekLoadedAsset<ParticleSystemAsset>(pending.Effect) : nullptr;
		if (!loaded)
			return;
		std::string error;
		ParticleSystemEdit::Edit edit;
		edit.Name = pending.Name;
		if (!ParticleSystemEdit::WriteData(context, pending.Effect, loaded->GetData(), edit, &error))
			ST_WARN("{}: {}", pending.Name, error);
		context.GetUndoStack().BreakMerge();
	}

	const PropertyInfo& ParticleSystemEditor::GetPropertyInfo(const ParticleFieldDescriptor& field)
	{
		const auto found = m_PropertyInfos.find(&field);
		if (found != m_PropertyInfos.end())
			return found->second;
		PropertyType type = PropertyType::Float;
		switch (field.Type)
		{
			case ParticleFieldType::Bool:    type = PropertyType::Bool; break;
			case ParticleFieldType::Int:     type = PropertyType::Int; break;
			case ParticleFieldType::Vector2: type = PropertyType::Vec2; break;
			// A color (the Light's, lit particles' Albedo) gets the swatch and picker light components have.
			case ParticleFieldType::Vector3: type = field.Unit == "linear RGB" ? PropertyType::Color3 : PropertyType::Vec3; break;
			case ParticleFieldType::Enum:    type = PropertyType::Enum; break;
			case ParticleFieldType::Asset:   type = PropertyType::Asset; break;
			case ParticleFieldType::Color:   type = PropertyType::Color4; break;
			case ParticleFieldType::Emitter: type = PropertyType::String; break;
			case ParticleFieldType::Float:
			case ParticleFieldType::Value:
			case ParticleFieldType::List:    type = PropertyType::Float; break;
		}
		std::string tooltip = field.Unit.empty() ? field.Description : fmt::format("{} ({})", field.Description, field.Unit);
		PropertyInfo info = MakeInfo(field.Name, type, field.Min, field.Max, std::move(tooltip));
		// Words as every other inspector shows names ("Rate Over Distance"); the document and the commands keep the keys.
		info.DisplayName = Utils::PascalCaseToDisplayName(field.Name);
		info.AssetFilter = field.AssetFilter;
		for (size_t i = 0; i < field.Options.size(); ++i)
			info.EnumValues.push_back(EnumValue { field.Options[i], static_cast<int32_t>(i), Utils::PascalCaseToDisplayName(field.Options[i]) });
		return m_PropertyInfos.emplace(&field, std::move(info)).first->second;
	}

	void ParticleSystemEditor::OpenPopup(const Popup& popup)
	{
		const bool sameValue = m_Popup && m_Popup->Effect == popup.Effect && m_Popup->Path == popup.Path && m_Popup->Kind == popup.Kind;
		m_Popup = popup;
		m_Popup->AnchorMin = ImGui::GetItemRectMin();
		m_Popup->AnchorMax = ImGui::GetItemRectMax();
		m_OpenPopup = true;
		if (!sameValue)
		{
			m_CurveEditor = UI::CurveEditor();
			m_GradientEditor.ClearSelection();
		}
	}

	void ParticleSystemEditor::Apply(DrawState& state, const std::function<bool(ParticleSystemData&)>& change, std::string_view name, UI::ValueEditResult edit,
		const EditTarget& target)
	{
		const bool dragged = m_Pending && m_Pending->Effect == state.Effect;
		// A drag that was cancelled before it moved ends without a change: there is nothing to set.
		if (!edit.Changed && !(edit.Finished && dragged))
			return;
		ParticleSystemData data = state.Data;
		if (!change(data))
			return;
		// A finished edit that no drag previewed (a click, a menu choice, a value typed at once) is the command agents run.
		if (edit.Finished && !dragged)
		{
			if (std::optional<std::pair<std::string, nlohmann::json>> command = MakeCommand(state, data, target))
			{
				RunCommand(state, command->first, std::move(command->second));
				return;
			}
		}
		ParticleSystemEdit::Edit request;
		request.Name = std::string(name);
		request.Preview = !edit.Finished;
		std::string error;
		if (ParticleSystemEdit::WriteData(state.Context, state.Effect, data, request, &error))
			m_Error.clear();
		else
			m_Error = error;
		if (request.Preview)
		{
			m_Pending = PendingPreview { state.Effect, request.Name };
		}
		else
		{
			// One undo step per finished edit: the next drag does not merge into it.
			state.Context.GetUndoStack().BreakMerge();
			m_Pending.reset();
		}
	}

	void ParticleSystemEditor::RunCommand(DrawState& state, std::string_view command, nlohmann::json parameters)
	{
		// A drag still previewing belongs to the content changed here: saved first, its own step.
		CommitPending(state.Context);
		parameters["asset"] = UUIDToJson(state.Effect);
		m_Error = StartEditorCommand(state.Panel.Runner, state.Context, state.Panel.Commands, command, parameters);
		state.Context.GetUndoStack().BreakMerge();
	}

	std::optional<std::pair<std::string, nlohmann::json>> ParticleSystemEditor::MakeCommand(const DrawState& state, const ParticleSystemData& edited,
		const EditTarget& target) const
	{
		const auto vec3 = [](const glm::vec3& value) { return nlohmann::json::array({ value.x, value.y, value.z }); };
		switch (target.TargetKind)
		{
			case EditTarget::Kind::Effect:
			{
				nlohmann::json properties;
				if (target.Key == "Seed")
					properties["Seed"] = edited.Seed;
				else if (target.Key == "LODDistance")
					properties["LODDistance"] = edited.LODDistance;
				else if (target.Key == "CullDistance")
					properties["CullDistance"] = edited.CullDistance;
				else if (target.Key == "BoundsCenter")
					properties["Bounds"] = { { "Center", vec3(edited.BoundsCenter) } };
				else if (target.Key == "BoundsExtents")
					properties["Bounds"] = { { "Extents", vec3(edited.BoundsExtents) } };
				else
					return std::nullopt;
				return std::pair<std::string, nlohmann::json>("vfx.set", { { "properties", std::move(properties) } });
			}
			case EditTarget::Kind::Emitter:
			{
				if (target.Emitter >= state.Data.Emitters.size() || target.Emitter >= edited.Emitters.size())
					return std::nullopt;
				const ParticleEmitterData& emitter = edited.Emitters[target.Emitter];
				nlohmann::json properties;
				if (target.Key == "Enabled")
					properties["Enabled"] = emitter.Enabled;
				else if (target.Key == "Capacity")
					properties["Capacity"] = emitter.Capacity;
				else
					return std::nullopt;
				return std::pair<std::string, nlohmann::json>("vfx.set", { { "emitter", state.Data.Emitters[target.Emitter].Name }, { "properties", std::move(properties) } });
			}
			case EditTarget::Kind::Field:
			{
				const ParticleModuleDescriptor* descriptor = state.Registry.Find(target.Path.Module);
				const ParticleFieldValue* value = FindFieldValue(edited, target.Path.Emitter, target.Path.Module, target.Path.Field, -1, 0);
				if (!descriptor || !value || target.Path.Field >= descriptor->Fields.size() || target.Path.Emitter >= state.Data.Emitters.size())
					return std::nullopt;
				const ParticleFieldDescriptor& field = descriptor->Fields[target.Path.Field];
				nlohmann::json properties;
				properties[field.Name] = ParticleModuleRegistry::FieldToJson(field, *value);
				return std::pair<std::string, nlohmann::json>("vfx.set", { { "emitter", state.Data.Emitters[target.Path.Emitter].Name },
					{ "module", target.Path.Module }, { "properties", std::move(properties) } });
			}
			case EditTarget::Kind::Parameter:
			{
				if (target.Parameter >= edited.Parameters.size())
					return std::nullopt;
				const ParticleParameter& parameter = edited.Parameters[target.Parameter];
				nlohmann::json value;
				switch (parameter.Type)
				{
					case ParticleParameterType::Float:   value = parameter.Default.x; break;
					case ParticleParameterType::Vector3: value = vec3(glm::vec3(parameter.Default)); break;
					case ParticleParameterType::Color:
						value = nlohmann::json::array({ parameter.Default.x, parameter.Default.y, parameter.Default.z, parameter.Default.w });
						break;
				}
				return std::pair<std::string, nlohmann::json>("vfx.setParameter", { { "name", parameter.Name }, { "default", std::move(value) } });
			}
		}
		return std::nullopt;
	}

	const std::vector<UUID>& ParticleSystemEditor::FindUsers(DrawState& state)
	{
		// Every change of which entities play what is an edit of the scene (a command, an undo): the history's version says
		// when to look again, so the effect pool is not walked every frame.
		const uint64_t undoVersion = state.Context.GetUndoStack().GetVersion();
		if (m_Users.Effect == state.Effect && m_Users.EditScene == &state.EditScene && m_Users.UndoVersion == undoVersion)
			return m_Users.Entities;
		m_Users.Effect = state.Effect;
		m_Users.EditScene = &state.EditScene;
		m_Users.UndoVersion = undoVersion;
		m_Users.Entities.clear();
		const entt::registry& registry = state.EditScene.GetRegistry();
		for (const entt::entity handle : registry.view<ParticleSystemComponent>())
		{
			if (registry.get<ParticleSystemComponent>(handle).Effect == state.Effect)
				m_Users.Entities.push_back(Entity(handle, &state.EditScene).GetUUID());
		}
		std::sort(m_Users.Entities.begin(), m_Users.Entities.end(), [](UUID a, UUID b) { return static_cast<uint64_t>(a) < static_cast<uint64_t>(b); });
		return m_Users.Entities;
	}

	void ParticleSystemEditor::Draw(EditorPanelContext& panelContext, AssetHandle effect, std::string_view probeKey)
	{
		EditorContext& context = panelContext.Context;
		if (effect != m_Shown)
		{
			CommitPending(context);
			m_Shown = effect;
			m_Popup.reset();
			m_Error.clear();
		}
		const UI::ThemeColors& colors = UI::GetThemeColors();
		EditorAssetManager* assets = context.GetAssetManager();
		const Ref<Scene> scene = context.GetEditScene();
		if (!assets || !scene)
		{
			ImGui::TextDisabled("Open a project to edit effects.");
			return;
		}
		const Ref<ParticleSystemAsset> loaded = assets->PeekLoadedAsset<ParticleSystemAsset>(effect);
		if (!loaded)
		{
			if (assets->GetAssetState(effect) == AssetState::Failed)
			{
				UI::Banner(fmt::format("{}.Error", probeKey).c_str(), Icons::TriangleAlert, "This effect's file could not be read: the Console says why. Fix the "
					"file in a text editor, or undo the change that broke it.", colors.Error);
			}
			else
			{
				assets->RequestLoad(effect);
				ImGui::TextDisabled("Loading...");
			}
			return;
		}

		DrawState state { panelContext, context, effect, loaded, loaded->GetData(), ParticleModuleRegistry::GetProcessRegistry(), probeKey, *scene };
		ImGui::PushID(probeKey.data(), probeKey.data() + probeKey.size());
		DrawHeader(state);
		if (!m_Error.empty())
			UI::Banner(fmt::format("{}.Error", probeKey).c_str(), Icons::TriangleAlert, m_Error, colors.Error);
		// What its file holds that this engine does not know (a newer engine's), and the bake's own warnings: said before an edit
		// saves the effect without the former.
		if (!loaded->GetWarnings().empty())
		{
			std::string text = "This effect's file has warnings; a saved edit drops what this engine does not know:";
			for (const std::string& warning : loaded->GetWarnings())
				text += "\n" + warning;
			UI::Banner(fmt::format("{}.Warnings", probeKey).c_str(), Icons::TriangleAlert, text, colors.Warning);
		}
		DrawEffectValues(state);
		DrawParameters(state);
		for (size_t i = 0; i < state.Data.Emitters.size(); ++i)
			DrawEmitter(state, i);

		ImGui::Spacing();
		const std::string addEmitter = fmt::format("{}.AddEmitter", probeKey);
		const bool full = state.Data.Emitters.size() >= ParticleGPU::c_MaxEmitters;
		UI::ButtonStyle style;
		style.Enabled = !full;
		const std::string fullText = fmt::format("An effect holds at most {} emitters", ParticleGPU::c_MaxEmitters);
		if (UI::ActionButton(addEmitter.c_str(), Icons::Plus, "Add Emitter", full ? fullText.c_str() : "Add an emitter: a new one or a copy", style))
			ImGui::OpenPopup("AddEmitterMenu");
		if (ImGui::BeginPopup("AddEmitterMenu"))
		{
			const bool addNew = ImGui::MenuItem("New Emitter");
			UI::ItemProbe::Record(fmt::format("{}.New", addEmitter));
			if (addNew)
				RunCommand(state, "vfx.addEmitter", nlohmann::json::object());
			for (size_t i = 0; i < state.Data.Emitters.size(); ++i)
			{
				const ParticleEmitterData& emitter = state.Data.Emitters[i];
				const bool copy = ImGui::MenuItem(fmt::format("Copy of {}", emitter.Name).c_str());
				UI::ItemProbe::Record(fmt::format("{}.Copy{}", addEmitter, i));
				if (copy)
					RunCommand(state, "vfx.addEmitter", { { "copyOf", emitter.Name } });
			}
			ImGui::EndPopup();
		}
		DrawPopup(state);
		ImGui::PopID();
	}

	void ParticleSystemEditor::DrawHeader(DrawState& state)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ParticleSystemAsset& asset = *state.Loaded;
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextWrapped("%zu %s, %u particles at most, living up to %.1f s", state.Data.Emitters.size(), state.Data.Emitters.size() == 1 ? "emitter" : "emitters",
			asset.GetTotalCapacity(), asset.GetMaxLifetime());
		ImGui::PopStyleColor();

		// The entities of the scene that play it: an edit changes them all.
		const std::vector<UUID> users = FindUsers(state);
		const std::string usersText = users.empty() ? std::string("No entity of this scene plays it.")
			: users.size() == 1 ? std::string("One entity of this scene plays it.")
			: fmt::format("{} entities of this scene play it: an edit changes them all.", users.size());
		ImGui::PushStyleColor(ImGuiCol_Text, users.size() > 1 ? colors.Warning : colors.TextSecondary);
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(usersText.c_str());
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		UI::ItemProbe::Record(fmt::format("{}.Users", state.ProbeKey), true, 0, usersText);

		// The Scene view's preview of this effect: the selection's entities that play it, else (pinned) every one that does.
		const VFXPreview* preview = state.Context.FindVFXPreview();
		const bool playing = state.Context.IsPlaying();
		uint32_t previewed = 0;
		double time = 0.0;
		if (preview)
		{
			for (const VFXPreview::EffectStatus& status : preview->GetStatus())
			{
				if (status.Effect != state.Effect)
					continue;
				if (previewed == 0)
					time = status.Time;
				++previewed;
			}
		}
		const bool usable = preview != nullptr && !playing && !users.empty();
		const char* reason = playing ? "The game is playing: its effects play there"
			: users.empty() ? "Place the effect in the scene to preview it: drag it into the Scene view, or Shift+A > Effects" : nullptr;
		const auto run = [&](const char* action)
		{
			nlohmann::json parameters = { { "action", action } };
			// Nothing of it previewed yet: every entity that plays it is pinned, so Play plays the effect shown here.
			if (previewed == 0)
			{
				nlohmann::json entities = nlohmann::json::array();
				for (const UUID entity : users)
					entities.push_back(UUIDToJson(entity));
				parameters["entities"] = std::move(entities);
			}
			RunEditorCommandDeferred(state.Panel.Runner, state.Context, state.Panel.Commands, "vfx.preview", parameters);
		};
		const bool running = preview && previewed > 0 && preview->GetState() == VFXPreview::State::Playing;
		const std::string playId = fmt::format("{}.{}", state.ProbeKey, running ? "Pause" : "Play");
		if (UI::IconButton(playId.c_str(), running ? Icons::Pause : Icons::Play, reason ? reason : running ? "Pause the preview" : "Play the preview in the Scene view",
			usable))
		{
			run(running ? "pause" : "play");
		}
		ImGui::SameLine();
		const std::string restartId = fmt::format("{}.Restart", state.ProbeKey);
		if (UI::IconButton(restartId.c_str(), Icons::RotateCcw, reason ? reason : "Play the preview from its start", usable))
			run("restart");
		ImGui::SameLine();
		const std::string stopId = fmt::format("{}.Stop", state.ProbeKey);
		if (UI::IconButton(stopId.c_str(), Icons::Square, reason ? reason : "Stop the preview and remove its particles", usable && previewed > 0))
			run("stop");
		ImGui::SameLine();

		std::string text;
		if (playing)
			text = "The game is playing: its effects play there.";
		else if (users.empty())
			text = "Place it in the scene to preview it: drag it into the Scene view, or Shift+A > Effects.";
		else if (previewed == 0)
			text = "Play previews every entity that plays it in the Scene view.";
		else
		{
			// The time within the effect's cycle: a total since Play says nothing about what is on screen.
			const double cycle = GetCycleSeconds(asset);
			text = cycle > 0.0 ? fmt::format("{} previewed, {:.1f} of {:.1f} s", previewed, std::fmod(time, cycle), cycle)
				: fmt::format("{} previewed, {:.1f} s", previewed, time);
		}
		ImGui::AlignTextToFramePadding();
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		// Wrapped at the panel's edge: a narrow Asset tab shows all of it on more lines.
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(text.c_str());
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		UI::ItemProbe::Record(fmt::format("{}.Status", state.ProbeKey), true, 0, text);
	}

	void ParticleSystemEditor::DrawEffectValues(DrawState& state)
	{
		const ParticleSystemData& data = state.Data;
		const std::string id = fmt::format("{}.Effect", state.ProbeKey);
		const std::string summary = fmt::format("bounds {:g} x {:g} x {:g} m", data.BoundsExtents.x * 2.0f, data.BoundsExtents.y * 2.0f, data.BoundsExtents.z * 2.0f);
		if (!UI::SectionHeader(id.c_str(), fmt::format("{}  Effect", Icons::Flame).c_str(), ImGuiTreeNodeFlags_None, summary))
			return;
		if (!UI::BeginPropertyTable("EffectValues"))
			return;
		static const PropertyInfo s_Seed = MakeInfo("Seed", PropertyType::UInt, 0.0f, 0.0f, "Mixed into every instance's random seed: another seed, other particles");
		static const PropertyInfo s_Center = MakeInfo("Bounds Center", PropertyType::Vec3, 0.0f, 0.0f,
			"The middle of the box the effect's particles stay in, in the effect's frame (m): culling and collision use it");
		static const PropertyInfo s_Extents = MakeInfo("Bounds Extents", PropertyType::Vec3, 0.01f, 10000.0f, "Half the box's size (m)");
		static const PropertyInfo s_LOD = MakeInfo("LOD Distance", PropertyType::Float, 0.0f, 100000.0f, "Beyond it spawn rates fall off toward the cull distance (m)");
		static const PropertyInfo s_Cull = MakeInfo("Cull Distance", PropertyType::Float, 0.0f, 100000.0f, "Beyond it the effect neither simulates nor draws (m)");
		const auto row = [&](const PropertyInfo& info, PropertyValue value, const char* key, const std::function<void(ParticleSystemData&, const PropertyValue&)>& set)
		{
			const std::string probe = fmt::format("{}.{}", id, key);
			UI::PropertyLabel(info.DisplayName, info.Tooltip, probe);
			const PropertyEditResult result = DrawPropertyWidget(info, value, state.EditScene, PropertyWidgetOptions { .ProbeKey = probe });
			EditTarget target;
			target.TargetKind = EditTarget::Kind::Effect;
			target.Key = key;
			Apply(state, [&](ParticleSystemData& edited) { set(edited, value); return true; }, fmt::format("Set {}", info.DisplayName), { result.Changed, result.Finished },
				target);
		};
		row(s_Seed, data.Seed, "Seed", [](ParticleSystemData& edited, const PropertyValue& value) { edited.Seed = std::get<uint32_t>(value); });
		row(s_Center, data.BoundsCenter, "BoundsCenter", [](ParticleSystemData& edited, const PropertyValue& value) { edited.BoundsCenter = std::get<glm::vec3>(value); });
		row(s_Extents, data.BoundsExtents, "BoundsExtents",
			[](ParticleSystemData& edited, const PropertyValue& value) { edited.BoundsExtents = glm::max(std::get<glm::vec3>(value), glm::vec3(0.01f)); });
		row(s_LOD, data.LODDistance, "LODDistance", [](ParticleSystemData& edited, const PropertyValue& value) { edited.LODDistance = std::get<float>(value); });
		row(s_Cull, data.CullDistance, "CullDistance", [](ParticleSystemData& edited, const PropertyValue& value) { edited.CullDistance = std::get<float>(value); });
		UI::EndPropertyTable();
	}

	void ParticleSystemEditor::DrawParameters(DrawState& state)
	{
		const ParticleSystemData& data = state.Data;
		const std::string id = fmt::format("{}.Parameters", state.ProbeKey);
		const std::string summary = data.Parameters.empty() ? std::string("none") : fmt::format("{}", data.Parameters.size());
		if (!UI::SectionHeader(id.c_str(), fmt::format("{}  Parameters", Icons::Sliders).c_str(), ImGuiTreeNodeFlags_None, summary))
			return;
		if (!data.Parameters.empty() && UI::BeginPropertyTable("Parameters"))
		{
			for (size_t i = 0; i < data.Parameters.size(); ++i)
			{
				const ParticleParameter& parameter = data.Parameters[i];
				const std::string probe = fmt::format("{}.Parameter{}", state.ProbeKey, i);
				UI::PropertyLabel(parameter.Name, fmt::format("A {} parameter: scripts set it per instance (IParticleControl::SetParameter); values that "
					"name it are multiplied by it. This is its default.", ParticleParameterTypeToString(parameter.Type)), probe);
				ImGui::PushID(static_cast<int>(i));
				const std::string removeId = fmt::format("{}.Remove", probe);
				if (UI::IconButton(removeId.c_str(), Icons::Trash2, "Remove the parameter (values must not name it)"))
					RunCommand(state, "vfx.setParameter", { { "name", parameter.Name }, { "remove", true } });
				ImGui::SameLine();
				static const PropertyInfo s_Float = MakeInfo("Default", PropertyType::Float, 0.0f, 0.0f, "");
				static const PropertyInfo s_Vector = MakeInfo("Default", PropertyType::Vec3, 0.0f, 0.0f, "");
				static const PropertyInfo s_Color = MakeInfo("Default", PropertyType::Color4, 0.0f, 0.0f, "");
				PropertyValue value;
				const PropertyInfo* info = &s_Float;
				switch (parameter.Type)
				{
					case ParticleParameterType::Float:   value = parameter.Default.x; break;
					case ParticleParameterType::Vector3: value = glm::vec3(parameter.Default); info = &s_Vector; break;
					case ParticleParameterType::Color:   value = parameter.Default; info = &s_Color; break;
				}
				const PropertyEditResult result = DrawPropertyWidget(*info, value, state.EditScene, PropertyWidgetOptions { .ProbeKey = probe });
				ImGui::PopID();
				Apply(state, [&](ParticleSystemData& edited)
				{
					if (i >= edited.Parameters.size())
						return false;
					glm::vec4& target = edited.Parameters[i].Default;
					if (const float* number = std::get_if<float>(&value))
						target.x = *number;
					else if (const glm::vec3* vector = std::get_if<glm::vec3>(&value))
						target = glm::vec4(*vector, target.w);
					else if (const glm::vec4* color = std::get_if<glm::vec4>(&value))
						target = *color;
					return true;
				}, "Set Parameter", { result.Changed, result.Finished }, EditTarget { EditTarget::Kind::Parameter, {}, 0, {}, i });
			}
			UI::EndPropertyTable();
		}
		const std::string addId = fmt::format("{}.AddParameter", state.ProbeKey);
		if (UI::ActionButton(addId.c_str(), Icons::Plus, "Add Parameter", "A number, vector or color scripts set per instance"))
			ImGui::OpenPopup("AddParameterMenu");
		if (ImGui::BeginPopup("AddParameterMenu"))
		{
			for (const char* type : { "Float", "Vector3", "Color" })
			{
				const bool add = ImGui::MenuItem(type);
				UI::ItemProbe::Record(fmt::format("{}.{}", addId, type));
				if (add)
					RunCommand(state, "vfx.setParameter", { { "name", UniqueParameterName(data) }, { "type", type } });
			}
			ImGui::EndPopup();
		}
	}

	void ParticleSystemEditor::DrawEmitter(DrawState& state, size_t index)
	{
		const ParticleEmitterData& emitter = state.Data.Emitters[index];
		const std::vector<ParticleEmitterSpawn>& spawns = state.Loaded->GetEmitterSpawns();
		const ParticleEmitterSpawn* spawn = index < spawns.size() ? &spawns[index] : nullptr;
		const std::string id = fmt::format("{}.Emitter{}", state.ProbeKey, index);
		std::string summary = emitter.Capacity > 0 ? fmt::format("{} particles", emitter.Capacity)
			: fmt::format("auto: {} particles", spawn ? spawn->DerivedCapacity : 0u);
		if (spawn && spawn->Child)
			summary += ", spawned by events";
		if (!emitter.Enabled)
			summary = "off, " + summary;
		ImGui::PushID(static_cast<int>(index));
		const bool open = UI::SectionHeader(id.c_str(), fmt::format("{}  {}", Icons::Sparkles, emitter.Name).c_str(), ImGuiTreeNodeFlags_DefaultOpen, summary);
		if (!open)
		{
			ImGui::PopID();
			return;
		}
		ImGui::Indent(ImGui::GetFontSize() * 0.5f);
		if (UI::BeginPropertyTable("Emitter"))
		{
			static const PropertyInfo s_Enabled = MakeInfo("Enabled", PropertyType::Bool, 0.0f, 0.0f, "A disabled emitter spawns nothing");
			static const PropertyInfo s_Capacity = MakeInfo("Capacity", PropertyType::UInt, 0.0f, 1000000.0f,
				"Particles alive at once; Auto sizes it from the spawn settings (rate times the longest lifetime, plus bursts)");
			const std::string enabledProbe = fmt::format("{}.Enabled", id);
			UI::PropertyLabel(s_Enabled.DisplayName, s_Enabled.Tooltip, enabledProbe);
			PropertyValue enabled = emitter.Enabled;
			const PropertyEditResult enabledEdit = DrawPropertyWidget(s_Enabled, enabled, state.EditScene, PropertyWidgetOptions { .ProbeKey = enabledProbe });
			Apply(state, [&](ParticleSystemData& edited)
			{
				edited.Emitters[index].Enabled = std::get<bool>(enabled);
				return true;
			}, enabledEdit.Finished && std::get<bool>(enabled) ? "Enable Emitter" : "Disable Emitter", { enabledEdit.Changed, enabledEdit.Finished },
				EditTarget { EditTarget::Kind::Emitter, "Enabled", index, {}, 0 });

			const std::string nameProbe = fmt::format("{}.Name", id);
			UI::PropertyLabel("Name", "Unique in the effect; sub-emitter entries follow a rename", nameProbe);
			std::string newName;
			if (m_TextField.Draw(nameProbe.c_str(), emitter.Name, newName) && newName != emitter.Name)
				RunCommand(state, "vfx.set", { { "emitter", emitter.Name }, { "properties", { { "Name", newName } } } });
			UI::ItemProbe::Record(nameProbe, true, 0, emitter.Name);

			const std::string capacityProbe = fmt::format("{}.Capacity", id);
			UI::PropertyLabel(s_Capacity.DisplayName, s_Capacity.Tooltip, capacityProbe);
			PropertyValue capacity = emitter.Capacity;
			PropertyWidgetOptions capacityOptions;
			capacityOptions.ProbeKey = capacityProbe;
			capacityOptions.ZeroLabel = "Auto";
			const PropertyEditResult capacityEdit = DrawPropertyWidget(s_Capacity, capacity, state.EditScene, capacityOptions);
			Apply(state, [&](ParticleSystemData& edited)
			{
				edited.Emitters[index].Capacity = std::get<uint32_t>(capacity);
				return true;
			}, "Set Capacity", { capacityEdit.Changed, capacityEdit.Finished }, EditTarget { EditTarget::Kind::Emitter, "Capacity", index, {}, 0 });
			UI::EndPropertyTable();
		}

		DrawModule(state, index, "Simulation", true);
		for (const ParticleModuleData& module : emitter.Modules)
			DrawModule(state, index, module.Type, false);
		DrawModule(state, index, "Renderer", true);

		const std::vector<std::string> addable = ParticleSystemEdit::GetAddableModules(emitter);
		const std::string addId = fmt::format("{}.AddModule", id);
		UI::ButtonStyle addStyle;
		addStyle.Enabled = !addable.empty();
		if (UI::ToolbarButton(addId.c_str(), Icons::Plus, "Add Module", addable.empty() ? "The emitter has every module" : "Add a module the emitter lacks", addStyle))
			ImGui::OpenPopup("AddModuleMenu");
		if (ImGui::BeginPopup("AddModuleMenu"))
		{
			for (const std::string& type : addable)
			{
				const ParticleModuleDescriptor* descriptor = state.Registry.Find(type);
				if (!descriptor)
					continue;
				const bool add = ImGui::MenuItem(descriptor->DisplayName.c_str());
				UI::ItemTooltip(descriptor->Description);
				UI::ItemProbe::Record(fmt::format("{}.{}", addId, type));
				if (add)
					RunCommand(state, "vfx.addModule", { { "emitter", emitter.Name }, { "module", type } });
			}
			ImGui::EndPopup();
		}
		ImGui::SameLine();
		const std::string removeId = fmt::format("{}.Remove", id);
		UI::ButtonStyle removeStyle;
		removeStyle.Enabled = state.Data.Emitters.size() > 1;
		if (UI::ToolbarButton(removeId.c_str(), Icons::Trash2, "Remove Emitter",
			removeStyle.Enabled ? "Remove the emitter and the sub-emitter entries that spawn it" : "An effect keeps at least one emitter", removeStyle))
			RunCommand(state, "vfx.removeEmitter", { { "emitter", emitter.Name } });
		ImGui::Unindent(ImGui::GetFontSize() * 0.5f);
		ImGui::Spacing();
		ImGui::PopID();
	}

	void ParticleSystemEditor::DrawModule(DrawState& state, size_t emitterIndex, const std::string& type, bool section)
	{
		const ParticleEmitterData& emitter = state.Data.Emitters[emitterIndex];
		const ParticleModuleDescriptor* descriptor = state.Registry.Find(type);
		const ParticleModuleData* module = FindModule(emitter, type);
		if (!descriptor || !module)
			return;
		const std::string id = fmt::format("{}.Emitter{}.{}", state.ProbeKey, emitterIndex, type);
		ImGui::PushID(type.c_str());
		const bool open = UI::SectionHeader(id.c_str(), descriptor->DisplayName.c_str(), ImGuiTreeNodeFlags_None, SummarizeModule(*descriptor, *module));
		if (ImGui::IsItemHovered() && !descriptor->Description.empty())
			UI::ItemTooltip(descriptor->Description);
		if (!open)
		{
			ImGui::PopID();
			return;
		}
		if (!section)
		{
			const std::string enabledId = fmt::format("{}.Enabled", id);
			bool enabled = module->Enabled;
			if (UI::ToggleChip(enabledId.c_str(), enabled ? Icons::Eye : Icons::EyeOff, enabled ? "Enabled" : "Disabled", &enabled, "Turn the module off without losing its values"))
				RunCommand(state, "vfx.set", { { "emitter", emitter.Name }, { "module", type }, { "properties", { { "Enabled", enabled } } } });
			ImGui::SameLine();
			const std::string removeId = fmt::format("{}.Remove", id);
			if (UI::ToolbarButton(removeId.c_str(), Icons::Trash2, "Remove", "Remove the module from the emitter"))
				RunCommand(state, "vfx.removeModule", { { "emitter", emitter.Name }, { "module", type } });
		}

		// Lists end the table: their entries are groups of fields of their own.
		bool tableOpen = UI::BeginPropertyTable("Fields");
		for (uint32_t fieldIndex = 0; fieldIndex < descriptor->Fields.size() && fieldIndex < module->Fields.size(); ++fieldIndex)
		{
			const ParticleFieldDescriptor& field = descriptor->Fields[fieldIndex];
			const FieldPath path { emitterIndex, type, fieldIndex, -1, 0 };
			const std::string probe = fmt::format("{}.{}", id, field.Name);
			if (field.Type != ParticleFieldType::List)
			{
				if (!tableOpen)
					tableOpen = UI::BeginPropertyTable("Fields");
				if (!tableOpen)
					continue;
				ImGui::PushID(static_cast<int>(fieldIndex));
				const PropertyInfo& info = GetPropertyInfo(field);
				UI::PropertyLabel(info.DisplayName, info.Tooltip, probe);
				DrawField(state, field, path, probe);
				ImGui::PopID();
				continue;
			}
			if (tableOpen)
			{
				UI::EndPropertyTable();
				tableOpen = false;
			}
			const auto* items = std::get_if<std::vector<ParticleListItem>>(&module->Fields[fieldIndex]);
			if (!items)
				continue;
			ImGui::PushID(static_cast<int>(fieldIndex));
			UI::PropertyGroupHeading(fmt::format("{} ({} of at most {})", GetPropertyInfo(field).DisplayName, items->size(), field.MaxItems), probe);
			const EditTarget listTarget { EditTarget::Kind::Field, {}, 0, FieldPath { emitterIndex, type, fieldIndex, -1, 0 }, 0 };
			for (size_t item = 0; item < items->size(); ++item)
			{
				ImGui::PushID(static_cast<int>(item));
				const std::string itemProbe = fmt::format("{}{}", probe, item);
				const std::string removeId = fmt::format("{}.Remove", itemProbe);
				if (UI::IconButton(removeId.c_str(), Icons::Trash2, "Remove the entry"))
				{
					Apply(state, [&](ParticleSystemData& edited)
					{
						ParticleFieldValue* list = FindFieldValue(edited, emitterIndex, type, fieldIndex, -1, 0);
						auto* entries = list ? std::get_if<std::vector<ParticleListItem>>(list) : nullptr;
						if (!entries || item >= entries->size())
							return false;
						entries->erase(entries->begin() + static_cast<std::ptrdiff_t>(item));
						return true;
					}, fmt::format("Remove {} Entry", GetPropertyInfo(field).DisplayName), { true, true }, listTarget);
				}
				if (UI::BeginPropertyTable("Entry"))
				{
					for (uint32_t itemField = 0; itemField < field.Items.size(); ++itemField)
					{
						const ParticleFieldDescriptor& entryField = field.Items[itemField];
						const std::string entryProbe = fmt::format("{}.{}", itemProbe, entryField.Name);
						ImGui::PushID(static_cast<int>(itemField));
						const PropertyInfo& entryInfo = GetPropertyInfo(entryField);
						UI::PropertyLabel(entryInfo.DisplayName, entryInfo.Tooltip, entryProbe);
						DrawField(state, entryField, FieldPath { emitterIndex, type, fieldIndex, static_cast<int32_t>(item), itemField }, entryProbe);
						ImGui::PopID();
					}
					UI::EndPropertyTable();
				}
				ImGui::PopID();
			}
			const std::string addId = fmt::format("{}.Add", probe);
			UI::ButtonStyle addStyle;
			addStyle.Enabled = items->size() < field.MaxItems;
			if (UI::ToolbarButton(addId.c_str(), Icons::Plus, "Add Entry", addStyle.Enabled ? "Add an entry at its default values" : "The list is full", addStyle))
			{
				Apply(state, [&](ParticleSystemData& edited)
				{
					ParticleFieldValue* list = FindFieldValue(edited, emitterIndex, type, fieldIndex, -1, 0);
					auto* entries = list ? std::get_if<std::vector<ParticleListItem>>(list) : nullptr;
					if (!entries || entries->size() >= field.MaxItems)
						return false;
					ParticleListItem entry;
					for (const ParticleFieldDescriptor& entryField : field.Items)
						entry.Fields.push_back(entryField.Default);
					entries->push_back(std::move(entry));
					return true;
				}, fmt::format("Add {} Entry", GetPropertyInfo(field).DisplayName), { true, true }, listTarget);
			}
			ImGui::PopID();
		}
		if (tableOpen)
			UI::EndPropertyTable();
		ImGui::PopID();
	}

	UI::ValueEditResult ParticleSystemEditor::DrawField(DrawState& state, const ParticleFieldDescriptor& field, const FieldPath& path, const std::string& probe)
	{
		const ParticleFieldValue* current = FindFieldValue(state.Data, path.Emitter, path.Module, path.Field, path.Item, path.ItemField);
		if (!current)
			return {};
		if (field.Type == ParticleFieldType::Value)
			return DrawValue(state, field, path, probe, false);
		if (field.Type == ParticleFieldType::Color)
			return DrawColor(state, field, path, probe);

		const auto set = [this, &state, &field, &path](ParticleFieldValue value, UI::ValueEditResult edit)
		{
			Apply(state, [&](ParticleSystemData& edited)
			{
				ParticleFieldValue* target = FindFieldValue(edited, path.Emitter, path.Module, path.Field, path.Item, path.ItemField);
				if (!target)
					return false;
				*target = std::move(value);
				return true;
			}, fmt::format("Set {}", GetPropertyInfo(field).DisplayName), edit, EditTarget { EditTarget::Kind::Field, {}, 0, FieldPath { path.Emitter, path.Module, path.Field, -1, 0 }, 0 });
		};

		if (field.Type == ParticleFieldType::Emitter)
		{
			const std::string& value = std::get<std::string>(*current);
			UI::ValueEditResult result;
			ImGui::SetNextItemWidth(-1.0f);
			if (ImGui::BeginCombo(probe.c_str(), value.empty() ? "None" : value.c_str()))
			{
				for (const ParticleEmitterData& emitter : state.Data.Emitters)
				{
					if (ImGui::Selectable(emitter.Name.c_str(), emitter.Name == value) && emitter.Name != value)
					{
						result = { true, true };
						set(emitter.Name, result);
					}
				}
				ImGui::EndCombo();
			}
			UI::ItemProbe::Record(probe, true, 0, value);
			return result;
		}

		const PropertyInfo& info = GetPropertyInfo(field);
		PropertyValue value;
		switch (field.Type)
		{
			case ParticleFieldType::Bool:    value = std::get<bool>(*current); break;
			case ParticleFieldType::Int:
				value = static_cast<int32_t>(std::clamp<int64_t>(std::get<int64_t>(*current), std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
				break;
			case ParticleFieldType::Float:   value = std::get<float>(*current); break;
			case ParticleFieldType::Vector2: value = std::get<glm::vec2>(*current); break;
			case ParticleFieldType::Vector3: value = std::get<glm::vec3>(*current); break;
			case ParticleFieldType::Asset:   value = std::get<AssetHandle>(*current); break;
			case ParticleFieldType::Enum:
			{
				const std::string& option = std::get<std::string>(*current);
				const auto found = std::find(field.Options.begin(), field.Options.end(), option);
				value = static_cast<int32_t>(found == field.Options.end() ? 0 : found - field.Options.begin());
				break;
			}
			case ParticleFieldType::Emitter:
			case ParticleFieldType::Value:
			case ParticleFieldType::Color:
			case ParticleFieldType::List:
				return {};
		}
		const PropertyEditResult edit = DrawPropertyWidget(info, value, state.EditScene, PropertyWidgetOptions { .ProbeKey = probe });
		const UI::ValueEditResult result { edit.Changed, edit.Finished };
		if (!result.Changed && !result.Finished)
			return result;
		switch (field.Type)
		{
			case ParticleFieldType::Bool:    set(std::get<bool>(value), result); break;
			case ParticleFieldType::Int:     set(static_cast<int64_t>(std::get<int32_t>(value)), result); break;
			case ParticleFieldType::Float:   set(std::get<float>(value), result); break;
			case ParticleFieldType::Vector2: set(std::get<glm::vec2>(value), result); break;
			case ParticleFieldType::Vector3: set(std::get<glm::vec3>(value), result); break;
			case ParticleFieldType::Asset:   set(AssetHandle(std::get<UUID>(value)), result); break;
			case ParticleFieldType::Enum:
			{
				const int32_t option = std::get<int32_t>(value);
				if (option >= 0 && static_cast<size_t>(option) < field.Options.size())
					set(field.Options[static_cast<size_t>(option)], result);
				break;
			}
			case ParticleFieldType::Emitter:
			case ParticleFieldType::Value:
			case ParticleFieldType::Color:
			case ParticleFieldType::List:
				break;
		}
		return result;
	}

	UI::ValueEditResult ParticleSystemEditor::DrawValue(DrawState& state, const ParticleFieldDescriptor& field, const FieldPath& path, const std::string& probe,
		bool temperature)
	{
		const ParticleFieldValue* current = FindFieldValue(state.Data, path.Emitter, path.Module, path.Field, path.Item, path.ItemField);
		const ParticleValue* found = nullptr;
		if (temperature)
		{
			if (const auto* color = current ? std::get_if<ParticleColorValue>(current) : nullptr)
				found = &color->Temperature;
		}
		else if (current)
		{
			found = std::get_if<ParticleValue>(current);
		}
		if (!found)
			return {};
		ParticleValue value = *found;
		const float min = temperature ? c_MinTemperature : field.Min;
		const float max = temperature ? c_MaxTemperature : field.Max;
		const std::string name = temperature ? std::string("Temperature") : GetPropertyInfo(field).DisplayName;
		const EditTarget target { EditTarget::Kind::Field, {}, 0, FieldPath { path.Emitter, path.Module, path.Field, -1, 0 }, 0 };
		UI::ValueEditResult result;
		const auto write = [&](const ParticleValue& written, UI::ValueEditResult edit)
		{
			Apply(state, [&](ParticleSystemData& edited)
			{
				ParticleFieldValue* target = FindFieldValue(edited, path.Emitter, path.Module, path.Field, path.Item, path.ItemField);
				if (!target)
					return false;
				if (temperature)
				{
					auto* color = std::get_if<ParticleColorValue>(target);
					if (!color)
						return false;
					color->Temperature = written;
					return true;
				}
				auto* number = std::get_if<ParticleValue>(target);
				if (!number)
					return false;
				*number = written;
				return true;
			}, fmt::format("Set {}", name), edit, target);
			result |= edit;
		};

		ImGui::PushID(temperature ? "Temperature" : "Value");
		const std::string modeId = fmt::format("{}.Mode", probe);
		const char* modeName = c_ValueModeNames[static_cast<size_t>(value.Mode)];
		const std::string modeTooltip = value.Parameter.empty() ? fmt::format("{} (click to change)", modeName)
			: fmt::format("{}, times the parameter {} (click to change)", modeName, value.Parameter);
		if (UI::IconButton(modeId.c_str(), Icons::ChevronDown, modeTooltip.c_str()))
			ImGui::OpenPopup("ModeMenu");
		if (ImGui::BeginPopup("ModeMenu"))
		{
			for (size_t i = 0; i < c_ValueModeNames.size(); ++i)
			{
				const ParticleValueMode mode = static_cast<ParticleValueMode>(i);
				const bool chosen = ImGui::MenuItem(c_ValueModeNames[i], nullptr, value.Mode == mode);
				UI::ItemProbe::Record(fmt::format("{}.{}", modeId, c_ValueModeKeys[i]));
				if (chosen && value.Mode != mode)
					write(ConvertValue(value, mode), { true, true });
			}
			if (ImGui::BeginMenu("Times Parameter"))
			{
				const bool none = ImGui::MenuItem("None", nullptr, value.Parameter.empty());
				UI::ItemProbe::Record(fmt::format("{}.Parameter", modeId));
				if (none && !value.Parameter.empty())
				{
					ParticleValue edited = value;
					edited.Parameter.clear();
					write(edited, { true, true });
				}
				for (const ParticleParameter& parameter : state.Data.Parameters)
				{
					if (parameter.Type != ParticleParameterType::Float)
						continue;
					const bool chosen = ImGui::MenuItem(parameter.Name.c_str(), nullptr, value.Parameter == parameter.Name);
					UI::ItemProbe::Record(fmt::format("{}.Parameter.{}", modeId, parameter.Name));
					if (chosen && value.Parameter != parameter.Name)
					{
						ParticleValue edited = value;
						edited.Parameter = parameter.Name;
						write(edited, { true, true });
					}
				}
				ImGui::EndMenu();
			}
			const bool curveMode = value.Mode == ParticleValueMode::Curve || value.Mode == ParticleValueMode::CurveRange;
			const bool presetsOpen = curveMode && ImGui::BeginMenu("Curve Preset");
			if (curveMode)
				UI::ItemProbe::Record(fmt::format("{}.Presets", modeId));
			if (presetsOpen)
			{
				const float low = max > min ? std::max(min, 0.0f) : 0.0f;
				const float high = max > min ? std::min(max, std::max(low + 1.0f, value.Curve.GetValueRange().y)) : std::max(1.0f, value.Curve.GetValueRange().y);
				for (uint8_t i = 0; i < static_cast<uint8_t>(UI::CurvePreset::Count); ++i)
				{
					const UI::CurvePreset preset = static_cast<UI::CurvePreset>(i);
					const bool chosen = ImGui::MenuItem(UI::GetCurvePresetName(preset));
					UI::ItemProbe::Record(fmt::format("{}.Preset{}", modeId, i));
					if (chosen)
					{
						ParticleValue edited = value;
						edited.Curve = UI::MakeCurvePreset(preset, low, high);
						if (edited.Mode == ParticleValueMode::CurveRange)
							edited.CurveMax = edited.Curve;
						write(edited, { true, true });
					}
				}
				ImGui::EndMenu();
			}
			ImGui::EndPopup();
		}
		ImGui::SameLine();

		PropertyInfo info = temperature ? MakeInfo("Temperature", PropertyType::Float, c_MinTemperature, c_MaxTemperature,
			"The color is a blackbody's at this temperature, in kelvin: flames 1000 to 1900 K, a candle 1900 K, daylight 6500 K") : GetPropertyInfo(field);
		info.Type = PropertyType::Float;
		// A temperature shows the colors it makes: a swatch before a number, a strip under a curve.
		const UI::CurveValueColor temperatureColor = temperature ? UI::CurveValueColor(&GetTemperatureColor) : UI::CurveValueColor();
		const auto swatch = [&](float kelvin)
		{
			if (!temperature)
				return;
			const float size = ImGui::GetFrameHeight();
			const ImVec2 at = ImGui::GetCursorScreenPos();
			const glm::vec3 color = GetTemperatureColor(kelvin);
			ImGui::Dummy(ImVec2(size, size));
			ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + size, at.y + size), ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, 1.0f)),
				ImGui::GetStyle().FrameRounding);
			UI::ItemProbe::Record(fmt::format("{}.Swatch", probe), true, 0, fmt::format("{:.3f}, {:.3f}, {:.3f}", color.r, color.g, color.b));
			UI::ItemTooltip(fmt::format("The color at {:.0f} K", kelvin));
			ImGui::SameLine();
		};
		switch (value.Mode)
		{
			case ParticleValueMode::Constant:
			{
				PropertyValue number = value.Min;
				swatch(value.Min);
				const PropertyEditResult edit = DrawPropertyWidget(info, number, state.EditScene, PropertyWidgetOptions { .ProbeKey = probe });
				if (edit.Changed || edit.Finished)
				{
					ParticleValue edited = value;
					edited.Min = edited.Max = std::get<float>(number);
					write(edited, { edit.Changed, edit.Finished });
				}
				break;
			}
			case ParticleValueMode::Range:
			{
				if (ImGui::BeginTable("Range", 2, ImGuiTableFlags_SizingStretchSame))
				{
					std::array<PropertyValue, 2> bounds = { value.Min, value.Max };
					for (size_t i = 0; i < bounds.size(); ++i)
					{
						ImGui::TableNextColumn();
						const std::string boundProbe = fmt::format("{}.{}", probe, i == 0 ? "Min" : "Max");
						const PropertyEditResult edit = DrawPropertyWidget(info, bounds[i], state.EditScene, PropertyWidgetOptions { .ProbeKey = boundProbe });
						if (edit.Changed || edit.Finished)
						{
							ParticleValue edited = value;
							(i == 0 ? edited.Min : edited.Max) = std::get<float>(bounds[i]);
							write(edited, { edit.Changed, edit.Finished });
						}
					}
					ImGui::EndTable();
				}
				break;
			}
			case ParticleValueMode::Curve:
			case ParticleValueMode::CurveRange:
			{
				const std::array<const FloatCurve*, 2> curves = { &value.Curve, value.Mode == ParticleValueMode::CurveRange ? &value.CurveMax : nullptr };
				const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 4.0f);
				if (UI::MiniCurve("Curve", curves, ImVec2(width, ImGui::GetFrameHeight() * 1.5f), fmt::format("{}.Curve", probe), temperatureColor))
				{
					Popup popup;
					popup.Effect = state.Effect;
					popup.Path = path;
					popup.Kind = PopupKind::Curve;
					popup.Temperature = temperature;
					popup.Title = fmt::format("{}: {}", GetModuleDisplayName(state.Registry, path.Module), name);
					popup.Unit = temperature ? std::string("K") : field.Unit;
					popup.Min = min;
					popup.Max = max;
					OpenPopup(popup);
				}
				UI::ItemTooltip("Click to edit the curve");
				break;
			}
		}
		if (!value.Parameter.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
			ImGui::Text("times %s", value.Parameter.c_str());
			ImGui::PopStyleColor();
		}
		ImGui::PopID();
		return result;
	}

	UI::ValueEditResult ParticleSystemEditor::DrawColor(DrawState& state, const ParticleFieldDescriptor& field, const FieldPath& path, const std::string& probe)
	{
		const ParticleFieldValue* current = FindFieldValue(state.Data, path.Emitter, path.Module, path.Field, path.Item, path.ItemField);
		const ParticleColorValue* found = current ? std::get_if<ParticleColorValue>(current) : nullptr;
		if (!found)
			return {};
		const ParticleColorValue value = *found;
		UI::ValueEditResult result;
		const auto write = [&](const ParticleColorValue& written, UI::ValueEditResult edit)
		{
			Apply(state, [&](ParticleSystemData& edited)
			{
				ParticleFieldValue* target = FindFieldValue(edited, path.Emitter, path.Module, path.Field, path.Item, path.ItemField);
				auto* color = target ? std::get_if<ParticleColorValue>(target) : nullptr;
				if (!color)
					return false;
				// The temperature's own edits (DrawValue) write it alone: keep it.
				*color = written;
				return true;
			}, fmt::format("Set {}", GetPropertyInfo(field).DisplayName), edit, EditTarget { EditTarget::Kind::Field, {}, 0, FieldPath { path.Emitter, path.Module, path.Field, -1, 0 }, 0 });
			result |= edit;
		};

		ImGui::PushID("Color");
		const std::string modeId = fmt::format("{}.Mode", probe);
		const char* modeName = c_ColorModeNames[static_cast<size_t>(value.Mode)];
		const std::string modeTooltip = value.Parameter.empty() ? fmt::format("{} (click to change)", modeName)
			: fmt::format("{}, times the parameter {} (click to change)", modeName, value.Parameter);
		if (UI::IconButton(modeId.c_str(), Icons::ChevronDown, modeTooltip.c_str()))
			ImGui::OpenPopup("ColorModeMenu");
		if (ImGui::BeginPopup("ColorModeMenu"))
		{
			for (size_t i = 0; i < c_ColorModeNames.size(); ++i)
			{
				const ParticleColorMode mode = static_cast<ParticleColorMode>(i);
				const bool chosen = ImGui::MenuItem(c_ColorModeNames[i], nullptr, value.Mode == mode);
				UI::ItemProbe::Record(fmt::format("{}.{}", modeId, c_ColorModeKeys[i]));
				if (chosen && value.Mode != mode)
					write(ConvertColor(value, mode), { true, true });
			}
			if (ImGui::BeginMenu("Times Parameter"))
			{
				const bool none = ImGui::MenuItem("None", nullptr, value.Parameter.empty());
				UI::ItemProbe::Record(fmt::format("{}.Parameter", modeId));
				if (none && !value.Parameter.empty())
				{
					ParticleColorValue edited = value;
					edited.Parameter.clear();
					write(edited, { true, true });
				}
				for (const ParticleParameter& parameter : state.Data.Parameters)
				{
					if (parameter.Type != ParticleParameterType::Color)
						continue;
					const bool chosen = ImGui::MenuItem(parameter.Name.c_str(), nullptr, value.Parameter == parameter.Name);
					UI::ItemProbe::Record(fmt::format("{}.Parameter.{}", modeId, parameter.Name));
					if (chosen && value.Parameter != parameter.Name)
					{
						ParticleColorValue edited = value;
						edited.Parameter = parameter.Name;
						write(edited, { true, true });
					}
				}
				ImGui::EndMenu();
			}
			ImGui::EndPopup();
		}
		ImGui::SameLine();

		static const PropertyInfo s_Color = MakeInfo("Color", PropertyType::Color4, 0.0f, 0.0f, "Linear RGB and alpha");
		const auto drawTint = [&](const char* key)
		{
			PropertyValue color = value.Color;
			const PropertyEditResult edit = DrawPropertyWidget(s_Color, color, state.EditScene, PropertyWidgetOptions { .ProbeKey = fmt::format("{}.{}", probe, key) });
			if (edit.Changed || edit.Finished)
			{
				ParticleColorValue edited = value;
				edited.Color = std::get<glm::vec4>(color);
				write(edited, { edit.Changed, edit.Finished });
			}
		};
		// A row of its own under the color's: "Tint", "Temperature (K)" (the property table's rows, so each says what it is).
		const auto subRow = [&](const char* label, const char* tooltip, const char* key)
		{
			const std::string subProbe = fmt::format("{}.{}", probe, key);
			UI::PropertyLabel(label, tooltip, subProbe);
		};
		switch (value.Mode)
		{
			case ParticleColorMode::Color:
				drawTint("Color");
				break;
			case ParticleColorMode::Gradient:
			case ParticleColorMode::RandomFromGradient:
			{
				const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 4.0f);
				if (UI::GradientBar("Gradient", value.Gradient, ImVec2(width, ImGui::GetFrameHeight()), fmt::format("{}.Gradient", probe)))
				{
					Popup popup;
					popup.Effect = state.Effect;
					popup.Path = path;
					popup.Kind = PopupKind::Gradient;
					popup.Title = fmt::format("{}: {}", GetModuleDisplayName(state.Registry, path.Module), GetPropertyInfo(field).DisplayName);
					OpenPopup(popup);
				}
				UI::ItemTooltip("Click to edit the gradient");
				subRow("Tint", "Multiplies the gradient's colors (linear RGB and alpha)", "TintLabel");
				drawTint("Tint");
				break;
			}
			case ParticleColorMode::Temperature:
			{
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted("Temperature");
				subRow("Temperature (K)", "The color is a blackbody's at this temperature (kelvin), over the particle's life with a curve", "TemperatureLabel");
				result |= DrawValue(state, field, path, fmt::format("{}.Temperature", probe), true);
				subRow("Tint", "Multiplies the temperature's color (linear RGB and alpha)", "TintLabel");
				drawTint("Tint");
				break;
			}
		}
		ImGui::PopID();
		return result;
	}

	void ParticleSystemEditor::DrawPopup(DrawState& state)
	{
		const float fontSize = ImGui::GetFontSize();
		// The canvas and the bar are this wide; the popup sizes itself to them.
		const float contentWidth = fontSize * 30.0f;
		const float curveHeight = fontSize * 16.0f;
		if (m_OpenPopup && m_Popup)
		{
			// Under the widget that opened it, kept on the display (ImGui places popups by their size in the frame they
			// open, before an auto-sized popup knows it).
			const ImGuiStyle& style = ImGui::GetStyle();
			const ImGuiViewport* viewport = ImGui::GetMainViewport();
			// The canvas or bar, then the title, the point's or stop's fields, the hint and Done.
			const ImVec2 size(contentWidth + style.WindowPadding.x * 2.0f,
				(m_Popup->Kind == PopupKind::Curve ? curveHeight : fontSize * 4.0f) + ImGui::GetFrameHeightWithSpacing() * 7.0f + style.WindowPadding.y * 2.0f);
			const ImVec2 workMin = viewport->WorkPos;
			const ImVec2 workMax(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y);
			ImVec2 position(std::min(m_Popup->AnchorMin.x, workMax.x - size.x), m_Popup->AnchorMax.y);
			if (position.y + size.y > workMax.y)
				position.y = m_Popup->AnchorMin.y - size.y;
			position.x = std::max(position.x, workMin.x);
			position.y = std::clamp(position.y, workMin.y, std::max(workMin.y, workMax.y - size.y));
			m_PopupPosition = position;
			m_PopupPlaceFrames = 2;
			ImGui::OpenPopup("ValueEditor");
			m_OpenPopup = false;
		}
		if (m_PopupPlaceFrames > 0)
		{
			ImGui::SetNextWindowPos(m_PopupPosition);
			--m_PopupPlaceFrames;
		}
		if (!ImGui::BeginPopup("ValueEditor"))
		{
			m_PopupPlaceFrames = 0;
			return;
		}
		const ParticleFieldValue* current = m_Popup && m_Popup->Effect == state.Effect
			? FindFieldValue(state.Data, m_Popup->Path.Emitter, m_Popup->Path.Module, m_Popup->Path.Field, m_Popup->Path.Item, m_Popup->Path.ItemField) : nullptr;
		const ParticleColorValue* color = current ? std::get_if<ParticleColorValue>(current) : nullptr;
		const ParticleValue* number = !current ? nullptr : m_Popup->Temperature ? (color ? &color->Temperature : nullptr) : std::get_if<ParticleValue>(current);
		const bool curve = m_Popup && m_Popup->Kind == PopupKind::Curve && number &&
			(number->Mode == ParticleValueMode::Curve || number->Mode == ParticleValueMode::CurveRange);
		const bool gradient = m_Popup && m_Popup->Kind == PopupKind::Gradient && color &&
			(color->Mode == ParticleColorMode::Gradient || color->Mode == ParticleColorMode::RandomFromGradient);
		if (!curve && !gradient)
		{
			// The value is gone or no longer a curve or gradient (an undo, another editor): nothing to edit.
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}
		UI::Heading(m_Popup->Title, UI::TextSize::Body);
		UI::ItemProbe::Record(fmt::format("{}.Popup.Title", state.ProbeKey), true, 0, m_Popup->Title);
		// The popup sizes itself to its contents: this sets its width.
		ImGui::Dummy(ImVec2(contentWidth, 0.0f));
		const Popup popup = *m_Popup;
		const EditTarget target { EditTarget::Kind::Field, {}, 0, FieldPath { popup.Path.Emitter, popup.Path.Module, popup.Path.Field, -1, 0 }, 0 };
		const auto write = [&](const auto& apply, UI::ValueEditResult edit)
		{
			Apply(state, [&](ParticleSystemData& edited)
			{
				ParticleFieldValue* value = FindFieldValue(edited, popup.Path.Emitter, popup.Path.Module, popup.Path.Field, popup.Path.Item, popup.Path.ItemField);
				return value != nullptr && apply(*value);
			}, fmt::format("Edit {}", popup.Title), edit, target);
		};
		if (curve)
		{
			if (number->Mode == ParticleValueMode::CurveRange)
			{
				bool lower = !popup.Upper;
				bool upper = popup.Upper;
				if (UI::ToggleChip(fmt::format("{}.Popup.Lower", state.ProbeKey).c_str(), Icons::Spline, "Lower Curve", &lower, "Edit the curve values start from"))
					m_Popup->Upper = false;
				ImGui::SameLine();
				if (UI::ToggleChip(fmt::format("{}.Popup.Upper", state.ProbeKey).c_str(), Icons::Spline, "Upper Curve", &upper, "Edit the curve values reach up to"))
					m_Popup->Upper = true;
			}
			const bool editUpper = m_Popup->Upper && number->Mode == ParticleValueMode::CurveRange;
			FloatCurve edited = editUpper ? number->CurveMax : number->Curve;
			UI::CurveEditor::Options options;
			options.Min = popup.Min;
			options.Max = popup.Max;
			options.Unit = popup.Unit;
			if (popup.Temperature)
				options.ValueColor = &GetTemperatureColor;
			const std::string probe = fmt::format("{}.Popup.Curve", state.ProbeKey);
			options.ProbeKey = probe;
			const UI::ValueEditResult result = m_CurveEditor.Draw("Curve", edited, ImVec2(contentWidth, curveHeight), options, state.EditScene);
			write([&](ParticleFieldValue& target)
			{
				ParticleValue* value = nullptr;
				if (popup.Temperature)
				{
					auto* targetColor = std::get_if<ParticleColorValue>(&target);
					value = targetColor ? &targetColor->Temperature : nullptr;
				}
				else
				{
					value = std::get_if<ParticleValue>(&target);
				}
				if (!value)
					return false;
				(editUpper ? value->CurveMax : value->Curve) = edited;
				return true;
			}, result);
		}
		else
		{
			ColorGradient edited = color->Gradient;
			const UI::ValueEditResult result = m_GradientEditor.Draw("Gradient", edited, state.EditScene, fmt::format("{}.Popup.Gradient", state.ProbeKey));
			write([&](ParticleFieldValue& target)
			{
				auto* value = std::get_if<ParticleColorValue>(&target);
				if (!value)
					return false;
				value->Gradient = edited;
				return true;
			}, result);
		}
		ImGui::Spacing();
		if (UI::ActionButton(fmt::format("{}.Popup.Done", state.ProbeKey).c_str(), Icons::Check, "Done", "Close the editor (clicking outside it does too)"))
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}

}
