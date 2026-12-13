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
#include <vector>

namespace Strata
{

	class EditorContext;
	class ParticleSystemAsset;
	class Scene;
	struct EditorPanelContext;
	struct ParticleFieldDescriptor;
	struct ParticleSystemData;

	// The effect editor of the Asset tab (an effect's ".stparticles" document): a header with the effect's totals, the entities
	// of the scene that play it and the Scene view preview's controls (vfx.preview: with nothing of it selected they preview
	// every entity that plays it), the effect's own values, its parameters, and a card per emitter (enabled, name, capacity)
	// with its modules as sections (Simulation first, Renderer last), each with its summary, its fields and an Add Module menu
	// of the types the emitter lacks. Labels are the fields' names split into words. Numbers are constant fields, two fields
	// for a range or a small curve that opens the curve editor (UI/CurveEditor); colors a swatch, a gradient bar that opens
	// the gradient editor (UI/GradientEditor) or a temperature in kelvin, drawn in its blackbody colors. A value being dragged
	// previews in the loaded effect (ParticleSystemEdit: the Scene view follows it) and is saved, one undo step, when the
	// drag ends; every other edit (a click, a menu choice, structure) runs its vfx.* command as the person's
	// (CommandSource::UI: the activity journal records it). Main thread only.
	class ParticleSystemEditor
	{
	public:
		// Draws the effect (or why it cannot be edited: loading, failed). `probeKey` prefixes the ItemProbe keys:
		// "<probeKey>.Play", ".Pause", ".Restart", ".Stop", ".Status", ".Effect.<Field>", ".Parameter<i>", ".AddParameter",
		// ".Emitter<i>" (the card), ".Emitter<i>.<Name|Enabled|Capacity|Remove|AddModule>", ".Emitter<i>.<Module>" (its
		// section) and ".Emitter<i>.<Module>.<Field>" (".Mode" the value's mode button, ".Curve" its curve, ".Gradient" its
		// bar), ".AddEmitter", ".Error"; the open curve or gradient editor ".Popup.Curve" or ".Popup.Gradient" and its ".Popup.Done".
		// The header's play button is ".Play" while the preview is not playing, ".Pause" while it is.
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
			std::string Unit; // The values' ("K" for a temperature)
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

		// What a finished edit changes, for the command that saves it: one value of the effect (vfx.set without emitter: Key
		// "Seed", "BoundsCenter", "BoundsExtents", "LODDistance" or "CullDistance"), of an emitter (Key "Enabled" or
		// "Capacity"), a module's field (Path: a list entry's field saves its whole list) or a parameter's default
		// (vfx.setParameter).
		struct EditTarget
		{
			enum class Kind : uint8_t
			{
				Effect = 0,
				Emitter,
				Field,
				Parameter
			};
			Kind TargetKind = Kind::Field;
			std::string Key;
			size_t Emitter = 0;
			FieldPath Path;
			size_t Parameter = 0;
		};

		// The entities of the edited scene that play the shown effect, found again when the scene or its history changes.
		struct Users
		{
			AssetHandle Effect = UUID::Null();
			const Scene* EditScene = nullptr;
			uint64_t UndoVersion = 0;
			std::vector<UUID> Entities;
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

		// Applies a change of the effect's data: a preview while `edit` is only Changed; once it is Finished, the save of a drag
		// that previewed (one undo step), or else the command of `target` (one undo step, journaled). `change` returns false
		// to apply nothing.
		void Apply(DrawState& state, const std::function<bool(ParticleSystemData&)>& change, std::string_view name, UI::ValueEditResult edit,
			const EditTarget& target);
		// Runs a vfx.* command as the person's (CommandSource::UI), after saving a drag still previewing; its failure shows in
		// the banner.
		void RunCommand(DrawState& state, std::string_view command, nlohmann::json parameters);
		// The command that saves `target`'s value in `edited` (vfx.set or vfx.setParameter) and its parameters.
		std::optional<std::pair<std::string, nlohmann::json>> MakeCommand(const DrawState& state, const ParticleSystemData& edited, const EditTarget& target) const;
		const std::vector<UUID>& FindUsers(DrawState& state);
		const PropertyInfo& GetPropertyInfo(const ParticleFieldDescriptor& field);
		void OpenPopup(const Popup& popup);

	private:
		AssetHandle m_Shown = UUID::Null();
		std::optional<PendingPreview> m_Pending;
		std::optional<Popup> m_Popup;
		bool m_OpenPopup = false;
		// Where the popup goes, held for the frame it opens and the one it first shows in (ImGui hides an auto-sized window for
		// a frame and then places a popup by itself, which would move it after it showed).
		ImVec2 m_PopupPosition = ImVec2(0.0f, 0.0f);
		uint32_t m_PopupPlaceFrames = 0;
		UI::CurveEditor m_CurveEditor;
		UI::GradientEditor m_GradientEditor;
		UI::CommitTextField m_TextField;
		std::string m_Error;
		std::unordered_map<const ParticleFieldDescriptor*, PropertyInfo> m_PropertyInfos;
		Users m_Users;
	};

}
