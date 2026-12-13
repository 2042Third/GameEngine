#pragma once

#include "UI/CurveEditor.h"
#include "UI/GradientEditor.h"
#include "UI/Widgets.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Reflection/Property.h>

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Strata
{

	class EditorContext;
	class ParticleSystemAsset;
	struct EditorPanelContext;
	struct ParticleFieldDescriptor;
	struct ParticleSystemData;

	// The effect editor of the Asset tab (an effect's ".stparticles" document): a header with the effect's totals and the
	// Scene view preview's controls (vfx.preview), the effect's own values, its parameters, and a card per emitter (enabled,
	// name, capacity) with its modules as sections (Simulation first, Renderer last), each with its summary, its fields and
	// an Add Module menu of the types the emitter lacks. Numbers are constant fields, two fields for a range or a small curve
	// that opens the curve editor (UI/CurveEditor); colors a swatch, a gradient bar that opens the gradient editor
	// (UI/GradientEditor) or a temperature. Edits go through ParticleSystemEdit: a value being dragged previews in the loaded
	// effect (the Scene view follows it) and is saved, one undo step, when the drag ends; structural edits run the same
	// changes as the vfx.* commands. Main thread only.
	class ParticleSystemEditor
	{
	public:
		// Draws the effect (or why it cannot be edited: loading, failed). `probeKey` prefixes the ItemProbe keys:
		// "<probeKey>.Play", ".Pause", ".Restart", ".Stop", ".Status", ".Effect.<Field>", ".Parameter<i>", ".AddParameter",
		// ".Emitter<i>" (the card), ".Emitter<i>.<Name|Enabled|Capacity|Remove|AddModule>", ".Emitter<i>.<Module>" (its
		// section) and ".Emitter<i>.<Module>.<Field>" (".Mode" the value's mode button, ".Curve" its curve, ".Gradient" its
		// bar), ".AddEmitter", ".Error"; the open curve or gradient editor ".Popup.Curve" or ".Popup.Gradient" and its ".Popup.Done".
		// Menu items are recorded under their button's key: ".AddEmitter.New", ".AddEmitter.Copy<i>", ".AddParameter.<Type>",
		// ".Emitter<i>.AddModule.<Type>", "<field>.Mode.<Mode>", "<field>.Mode.Preset<i>", "<field>.Mode.Parameter(.<Name>)".
		void Draw(EditorPanelContext& panelContext, AssetHandle effect, std::string_view probeKey);
		// Saves a preview whose drag never finished (the panel was hidden or another asset shown during it).
		void CommitPending(EditorContext& context);

	private:
		// Where a field is: an emitter, a module type ("Simulation" and "Renderer" are the sections), the field's index and,
		// for List fields, an item and its field.
		struct FieldPath
		{
			size_t Emitter = 0;
			std::string Module;
			uint32_t Field = 0;
			int32_t Item = -1;
			uint32_t ItemField = 0;

			bool operator==(const FieldPath&) const = default;
		};

		// What the open popup edits: the value's curve (Upper: CurveRange's second; Temperature: a Temperature color's
		// curves) or the color's gradient.
		enum class PopupKind : uint8_t
		{
			Curve = 0,
			Gradient
		};

		struct Popup
		{
			AssetHandle Effect = UUID::Null();
			FieldPath Path;
			PopupKind Kind = PopupKind::Curve;
			bool Upper = false;
			bool Temperature = false;
			std::string Title;
			float Min = 0.0f;
			float Max = 0.0f;
			// The widget that opened it (screen units): the popup opens under it, kept on the display.
			ImVec2 AnchorMin;
			ImVec2 AnchorMax;
		};

		struct PendingPreview
		{
			AssetHandle Effect = UUID::Null();
			std::string Name;
		};

		struct DrawState;

		void DrawHeader(DrawState& state);
		void DrawEffectValues(DrawState& state);
		void DrawParameters(DrawState& state);
		void DrawEmitter(DrawState& state, size_t emitter);
		void DrawModule(DrawState& state, size_t emitter, const std::string& type, bool section);
		UI::ValueEditResult DrawField(DrawState& state, const ParticleFieldDescriptor& field, const FieldPath& path, const std::string& probe);
		UI::ValueEditResult DrawValue(DrawState& state, const ParticleFieldDescriptor& field, const FieldPath& path, const std::string& probe, bool temperature);
		UI::ValueEditResult DrawColor(DrawState& state, const ParticleFieldDescriptor& field, const FieldPath& path, const std::string& probe);
		void DrawPopup(DrawState& state);

		// Applies a change of the effect's data: a preview while `edit` is only Changed, a save (one undo step) once it is
		// Finished. `change` returns false to apply nothing.
		void Apply(DrawState& state, const std::function<bool(ParticleSystemData&)>& change, std::string_view name, UI::ValueEditResult edit);
		// Applies a change of the effect's content as the vfx.* commands make it (ParticleSystemEdit), saved at once.
		void ApplyContent(DrawState& state, const std::function<bool(nlohmann::json&, std::string*)>& change, std::string_view name);
		const PropertyInfo& GetPropertyInfo(const ParticleFieldDescriptor& field);
		void OpenPopup(const Popup& popup);

	private:
		AssetHandle m_Shown = UUID::Null();
		std::optional<PendingPreview> m_Pending;
		std::optional<Popup> m_Popup;
		bool m_OpenPopup = false;
		UI::CurveEditor m_CurveEditor;
		UI::GradientEditor m_GradientEditor;
		UI::CommitTextField m_TextField;
		std::string m_Error;
		std::unordered_map<const ParticleFieldDescriptor*, PropertyInfo> m_PropertyInfos;
	};

}
