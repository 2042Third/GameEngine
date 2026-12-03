#pragma once

#include <Strata/Input/KeyCodes.h>
#include <Strata/Input/MouseCodes.h>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// Where an editor action's chords are read. Two actions may share a chord unless their scopes can be active at once
	// (KeymapScopesOverlap).
	enum class KeymapScope : uint8_t
	{
		Global = 0,     // Anywhere in the editor (EditorLayer)
		Selection,      // The selection's shortcuts, in the panels that show it: the Scene view and the Hierarchy
		Viewport,       // The Scene view (and its 2D canvas mode)
		ViewportFly,    // The Scene view while the camera flies (the right button held); its other keys wait meanwhile
		GameView,       // The Game view
		Hierarchy,      // The Hierarchy
		Timeline,       // Timelines (the clip timeline)
		ContentBrowser, // The Content Browser
		Graph,          // The animation graph's canvases
		Performance     // The Performance panel
	};

	// "global", "selection", "viewport", "viewportFly", "gameView", "hierarchy", "timeline", "contentBrowser", "graph",
	// "performance".
	const char* KeymapScopeToString(KeymapScope scope);
	// Whether actions of the two scopes can be read in one frame, so that a chord bound in both would do two things: the same
	// scope, Global with every scope, and Selection with the panels that handle it (Viewport, Hierarchy).
	bool KeymapScopesOverlap(KeymapScope a, KeymapScope b);

	// The modifier keys of a chord (bit flags).
	namespace KeyModifier
	{
		enum : uint8_t
		{
			None = 0,
			Ctrl = 1 << 0,
			Shift = 1 << 1,
			Alt = 1 << 2,
			Super = 1 << 3 // The Windows key, Cmd on macOS
		};
	}

	// What a chord's input is.
	enum class KeyChordKind : uint8_t
	{
		Key = 0,     // A key pressed (KeyChord::Key)
		MouseButton, // A mouse button clicked (KeyChord::Button)
		MouseDrag,   // A drag of a mouse button: it starts with the click and lasts while the button is held
		Wheel        // The mouse wheel
	};

	// A key or mouse input with the modifiers held. Key chords match their modifiers exactly (Shift+F is not F); mouse chords
	// match while at least their modifiers are held (Shift may speed up a fly that the right button started).
	struct KeyChord
	{
		KeyChordKind Kind = KeyChordKind::Key;
		KeyCode Key = 0;                   // KeyChordKind::Key
		MouseCode Button = Mouse::ButtonLeft; // KeyChordKind::MouseButton and MouseDrag
		uint8_t Modifiers = KeyModifier::None;

		static KeyChord FromKey(KeyCode key, uint8_t modifiers = KeyModifier::None);
		static KeyChord FromMouseButton(MouseCode button, uint8_t modifiers = KeyModifier::None);
		static KeyChord FromMouseDrag(MouseCode button, uint8_t modifiers = KeyModifier::None);
		static KeyChord FromWheel(uint8_t modifiers = KeyModifier::None);

		// Reads "Ctrl+Shift+Z", "F2", "Delete", "KPDecimal", "Alt+LeftDrag", "MiddleDrag", "RightMouse", "Wheel": modifiers
		// (Ctrl, Shift, Alt, Super; in any order, each once) and then one key (named as InputNames names it) or mouse input
		// (<button>Mouse for a click, <button>Drag for a drag, with the button named as InputNames names it; Wheel). Case is
		// ignored. Nothing (with the reason) for anything else.
		static std::optional<KeyChord> Parse(std::string_view text, std::string* outError = nullptr);
		// The chord as menus show it and Parse reads it back: modifiers in the order Ctrl, Shift, Alt, Super, then the input.
		std::string ToString() const;

		bool operator==(const KeyChord& other) const = default;
	};

	// An editor action that keys or the mouse trigger: its id ("<area>.<action>", e.g. "edit.undo"), the name a list of
	// shortcuts shows, and where it is read.
	struct KeymapAction
	{
		std::string Id;
		std::string DisplayName;
		KeymapScope Scope = KeymapScope::Global;
	};

	// The editor's actions and the chords bound to them in each preset. A preset is a whole keymap; an action's chords are
	// either the same in every preset or chosen per preset. Two presets are built in: "Strata" (the editor's own keys) and
	// "Blender" (Strata's with Play on F5, so that Ctrl+P can parent as in Blender; not offered in the UI yet). The UI reads
	// chords through UI/KeymapInput, never by key. Main thread only.
	class EditorKeymap
	{
	public:
		static constexpr const char* c_StrataPreset = "Strata";
		static constexpr const char* c_BlenderPreset = "Blender";

		// A chord bound to two actions whose scopes overlap, in one preset.
		struct Conflict
		{
			std::string Preset;
			KeyChord Chord;
			std::string First;  // The action registered first
			std::string Second;
		};

		// No actions; the built-in presets, Strata active.
		EditorKeymap();
		// Every editor action with its chords (RegisterEditorKeymapActions, Editor/EditorKeymapActions.h).
		static EditorKeymap CreateDefault();

		// Adds an action. False (nothing changes) for an empty or taken id.
		bool AddAction(std::string id, std::string displayName, KeymapScope scope);
		// Binds a chord to an action in every preset (`preset` empty) or in one; an action's chords of a preset replace its
		// chords of every preset there. False (nothing changes) for an unknown action or preset, or a chord bound already.
		bool Bind(std::string_view action, const KeyChord& chord, std::string_view preset = {});

		const KeymapAction* FindAction(std::string_view id) const;
		// In registration order.
		const std::vector<KeymapAction>& GetActions() const { return m_Actions; }
		// The action's chords in the active preset, or in `preset`; empty for an unknown action.
		std::span<const KeyChord> GetChords(std::string_view action) const;
		std::span<const KeyChord> GetChords(std::string_view action, std::string_view preset) const;
		// The action's first chord in the active preset as menus show it ("Ctrl+Z"); empty when it has none.
		const std::string& GetDisplay(std::string_view action) const;

		const std::vector<std::string>& GetPresets() const { return m_Presets; }
		const std::string& GetPreset() const { return m_Preset; }
		// Makes a preset active. False (nothing changes) for an unknown one.
		bool SetPreset(std::string_view preset);

		// Every chord bound to two actions whose scopes overlap, in every preset.
		std::vector<Conflict> FindConflicts() const;
		// "Strata: Ctrl+Z is bound to edit.undo (global) and graph.undo (graph)".
		std::string DescribeConflict(const Conflict& conflict) const;
	private:
		struct ActionBindings
		{
			std::vector<KeyChord> Chords; // In every preset
			std::map<std::string, std::vector<KeyChord>, std::less<>> PresetChords;
		};

		std::optional<size_t> FindIndex(std::string_view id) const;
		void UpdateDisplay();
	private:
		std::vector<KeymapAction> m_Actions;
		std::vector<ActionBindings> m_Bindings; // Parallel to m_Actions
		std::map<std::string, size_t, std::less<>> m_Index;
		std::vector<std::string> m_Presets;
		std::string m_Preset;
		std::vector<std::string> m_Display; // Parallel to m_Actions, for the active preset
	};

}
