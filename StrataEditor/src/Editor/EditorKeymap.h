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

	// Where an editor action's chords are read. Two actions may share a chord unless their scopes can be read at once
	// (KeymapScopesOverlap).
	enum class KeymapScope : uint8_t
	{
		Global = 0,        // Anywhere in the editor (EditorLayer)
		Selection,         // The selection's shortcuts, in the panels that show it: the Scene view and the Hierarchy
		Viewport,          // The Scene view (and its 2D canvas mode)
		ViewportFly,       // The Scene view while the camera flies (the right button held); its other keys wait meanwhile
		ViewportOperation, // The Scene view while a tool's operation runs (a gizmo drag); its other keys and drags wait meanwhile
		GameView,          // The Game view
		Hierarchy,         // The Hierarchy
		Timeline,          // Timelines (the clip timeline)
		ContentBrowser,    // The Content Browser
		Graph,             // The animation graph's canvases
		Performance,       // The Performance panel
		Inspector,         // The Inspector's field under the mouse
		Curve              // The curve and gradient editors (an effect's values)
	};

	// "global", "selection", "viewport", "viewportFly", "viewportOperation", "gameView", "hierarchy", "timeline",
	// "contentBrowser", "graph", "performance", "inspector", "curve".
	const char* KeymapScopeToString(KeymapScope scope);
	// Whether actions of the two scopes can be read in one frame, so that a chord bound in both would do two things: the same
	// scope, Global with every scope, and Selection with the panels that handle it (Viewport, Hierarchy).
	bool KeymapScopesOverlap(KeymapScope a, KeymapScope b);

	// The modifier keys of a chord, a set of flags.
	enum class KeyModifier : uint8_t
	{
		None = 0,
		Ctrl = 1 << 0,
		Shift = 1 << 1,
		Alt = 1 << 2,
		Super = 1 << 3 // The Windows key, Cmd on macOS
	};

	constexpr KeyModifier operator|(KeyModifier a, KeyModifier b)
	{
		return static_cast<KeyModifier>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
	}

	constexpr KeyModifier operator&(KeyModifier a, KeyModifier b)
	{
		return static_cast<KeyModifier>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
	}

	// Every modifier of `modifiers` is in `held`.
	constexpr bool HasModifiers(KeyModifier held, KeyModifier modifiers)
	{
		return (held & modifiers) == modifiers;
	}

	// How many modifiers the set holds.
	int CountModifiers(KeyModifier modifiers);

	// What a chord's input is. A press and a drag of a button start on the same event (the button going down); a click is
	// another one (its release, when it never moved past the drag threshold), so a click and a drag of one button never
	// fire together: a plain right click can open a menu while a right drag flies.
	enum class KeyChordKind : uint8_t
	{
		Key = 0,    // A key pressed (KeyChord::Key)
		Modifiers,  // Only modifiers, held: a state read with KeymapInput::IsDown (Ctrl inverts snapping while held)
		MousePress, // A mouse button going down (KeyChord::Button)
		MouseClick, // A mouse button released without having moved past the drag threshold since it went down
		MouseDrag,  // A drag of a mouse button: it starts as the button goes down and lasts while the button is held
		Wheel       // The mouse wheel
	};

	// A key or mouse input with modifiers. A chord takes its modifiers exactly (Shift+F is not F), or, marked AnyModifiers,
	// whenever at least they are held (Shift may speed up a fly that the right button started). Where chords of actions that
	// are read together take the same input, the most specific wins: the one with more modifiers, and an exact chord over an
	// AnyModifiers one with as many (EditorKeymap::Takes). A middle drag can so orbit while Shift+middle pans.
	struct KeyChord
	{
		KeyChordKind Kind = KeyChordKind::Key;
		KeyCode Key = 0;                      // KeyChordKind::Key
		MouseCode Button = Mouse::ButtonLeft; // The mouse kinds
		KeyModifier Modifiers = KeyModifier::None;
		bool AnyModifiers = false;

		static KeyChord FromKey(KeyCode key, KeyModifier modifiers = KeyModifier::None);
		static KeyChord FromModifiers(KeyModifier modifiers);
		static KeyChord FromMousePress(MouseCode button, KeyModifier modifiers = KeyModifier::None);
		static KeyChord FromMouseClick(MouseCode button, KeyModifier modifiers = KeyModifier::None);
		static KeyChord FromMouseDrag(MouseCode button, KeyModifier modifiers = KeyModifier::None);
		static KeyChord FromWheel(KeyModifier modifiers = KeyModifier::None);
		// This chord taking its modifiers when at least they are held.
		KeyChord WithAnyModifiers() const;

		// Whether the chord takes its input with these modifiers held: exactly its own, or at least them (AnyModifiers).
		bool Accepts(KeyModifier held) const;
		// The two chords name one event (the same key, the same button going down for presses and drags, the same click, the
		// wheel, the same modifiers held), whatever their modifiers.
		bool IsSameInput(const KeyChord& other) const;
		// Which of two chords of one input wins where both accept the modifiers held (higher wins): two per modifier, and one
		// more for an exact chord.
		int GetSpecificity() const;

		// Reads "Ctrl+Shift+Z", "F2", "Delete", "KPDecimal", "Alt+LeftDrag", "MiddleDrag", "RightClick", "RightPress",
		// "Wheel", "Ctrl" (modifiers alone) and "Any+RightDrag" (any further modifiers): modifiers (Ctrl, Shift, Alt, Super,
		// and Any; in any order, each once) and then one key (named as InputNames names it) or mouse input (<button>Press,
		// <button>Click or <button>Drag, with the button named as InputNames names it; Wheel), or nothing more. Case is
		// ignored. Nothing (with the reason) for anything else.
		static std::optional<KeyChord> Parse(std::string_view text, std::string* outError = nullptr);
		// The chord as Parse reads it back: "Any" first, then the modifiers in the order Ctrl, Shift, Alt, Super, then the input.
		std::string ToString() const;
		// The chord as a person reads it in menus, tooltips and lists: "Ctrl+Z", "Alt+Left drag", "Middle drag", "Right
		// click", "Mouse wheel", "Left arrow", "Numpad .". Without "Any".
		std::string ToDisplayString() const;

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
	// either the same in every preset or chosen per preset (none, on purpose, in some). Two presets are built in: "Strata"
	// (the editor's own keys) and "Blender" (Strata's with Play on F5, so that Ctrl+P can parent as in Blender, Redo shown
	// as Ctrl+Shift+Z, and Shift+click toggling the selection; not offered in the UI yet). The UI reads chords through
	// UI/KeymapInput, never by key. Main thread only.
	class EditorKeymap
	{
	public:
		static constexpr const char* c_StrataPreset = "Strata";
		static constexpr const char* c_BlenderPreset = "Blender";

		// Two chords of actions whose scopes overlap, in one preset, that both take one input with the same modifiers held
		// and neither is more specific: the input would do two things.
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
		// chords of every preset there, and the first one is the one menus show. False (nothing changes) for an unknown action
		// or preset, or a chord bound already.
		bool Bind(std::string_view action, const KeyChord& chord, std::string_view preset = {});
		// Leaves the action without chords in one preset (its other presets keep theirs): the preset has no such operation.
		// False (nothing changes) for an unknown action or preset.
		bool Unbind(std::string_view action, std::string_view preset);

		const KeymapAction* FindAction(std::string_view id) const;
		// In registration order.
		const std::vector<KeymapAction>& GetActions() const { return m_Actions; }
		// The action's chords in the active preset, or in `preset`; empty for an unknown action.
		std::span<const KeyChord> GetChords(std::string_view action) const;
		std::span<const KeyChord> GetChords(std::string_view action, std::string_view preset) const;
		// The action's first chord in the active preset as a person reads it ("Ctrl+Z", "Alt+Left drag"); empty when it has
		// none.
		const std::string& GetDisplay(std::string_view action) const;

		// Whether the action takes an input: `input` is what happened (its kind, key or button, and the modifiers held, not
		// AnyModifiers). True when a chord of the action, in the active preset, is that input and accepts the modifiers, and
		// no chord of another action whose scope overlaps the action's takes it more specifically (KeyChord::GetSpecificity).
		// A ViewportOperation action yields only to other ViewportOperation actions: a running operation has the keys.
		bool Takes(std::string_view action, const KeyChord& input) const;

		const std::vector<std::string>& GetPresets() const { return m_Presets; }
		const std::string& GetPreset() const { return m_Preset; }
		// Makes a preset active. False (nothing changes) for an unknown one.
		bool SetPreset(std::string_view preset);
		// Changes with every binding and preset change (cached text that shows chords compares it).
		uint64_t GetVersion() const { return m_Version; }

		// Every input two actions whose scopes overlap would both take (Conflict), in every preset.
		std::vector<Conflict> FindConflicts() const;
		// "Strata: Ctrl+S is bound to edit.save (global) and graph.save (graph)".
		std::string DescribeConflict(const Conflict& conflict) const;
	private:
		struct ActionBindings
		{
			std::vector<KeyChord> Chords; // In every preset
			std::map<std::string, std::vector<KeyChord>, std::less<>> PresetChords;
		};

		std::optional<size_t> FindIndex(std::string_view id) const;
		bool IsPreset(std::string_view preset) const;
		void Changed();
	private:
		std::vector<KeymapAction> m_Actions;
		std::vector<ActionBindings> m_Bindings; // Parallel to m_Actions
		std::map<std::string, size_t, std::less<>> m_Index;
		std::vector<std::string> m_Presets;
		std::string m_Preset;
		std::vector<std::string> m_Display; // Parallel to m_Actions, for the active preset
		uint64_t m_Version = 0;
	};

}
