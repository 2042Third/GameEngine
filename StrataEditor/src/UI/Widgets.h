#pragma once

#include "UI/EditorFonts.h"

#include <imgui.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{
	struct TextureSpecification;
}

namespace Strata::UI
{

	// The editor's widget kit: Bedrock-styled controls built on ImGui. Sizes follow the current font (they scale with the
	// UI), colors come from the theme (UI/Theme.h), and every widget records its rectangle in the ItemProbe under its id,
	// so UI tests can find and click it. Ids are ImGui ids (unique within the current ID scope) and probe keys (give the
	// widgets tests look for a unique, stable id such as "Toolbar.Play").

	struct ButtonStyle
	{
		bool Enabled = true;
		// Drawn as "on": a toggle that is set, the current mode, the running play state.
		bool Active = false;
		// The color of the active state (the accent when unset), e.g. the play-state color of Play while playing.
		std::optional<ImVec4> ActiveColor;
		// Filled with the accent: the main action of its group (at most one per group).
		bool Primary = false;
	};

	// A frameless, square icon button (frame-height sized) for inline actions such as removing a row's item. Shows the
	// tooltip on hover. Returns true when clicked.
	bool IconButton(const char* id, const char* icon, const char* tooltip, bool enabled = true);

	// A toolbar button: an icon, optionally followed by a label, frame-height tall (square without a label), in the given
	// style. Returns true when clicked.
	bool ToolbarButton(const char* id, const char* icon, const char* label, const char* tooltip, const ButtonStyle& style = {});
	// The width ToolbarButton takes for the icon and label in the current font, to right-align buttons before drawing them.
	float GetToolbarButtonWidth(const char* icon, const char* label);

	// A rounded chip with an icon and a label on a translucent surface (for overlays such as the viewport's) that opens
	// something: a popup or a menu. Clicking a chip does not focus its window. Returns true when clicked.
	bool Chip(const char* id, const char* icon, const char* label, const char* tooltip);
	// A chip that toggles a setting: accent-tinted while on. Flips *value when clicked and returns true then. A setting that
	// is on but has nothing to do now (inEffect false, e.g. preview lighting in a scene with lights of its own) is drawn
	// muted, only outlined in the accent. The probe records the icon's color.
	bool ToggleChip(const char* id, const char* icon, const char* label, bool* value, const char* tooltip, bool inEffect = true);
	// The width a chip with this icon and label takes, e.g. to align one to the right.
	float ChipWidth(const char* icon, const char* label);
	// What a strip of chips keeps across frames (ChipStrip): the widths its chips take with their labels, from which chip on
	// they are drawn as icons, and the chips that start a row of their own.
	struct ChipStripState
	{
		std::vector<std::pair<float, float>> Widths; // Each chip's with its label and as an icon
		size_t FirstIcon = SIZE_MAX;
		std::vector<size_t> RowStarts; // The chips after the first row's that start a row, in order
		uint32_t Rows = 1;             // The rows the strip takes: what the toolbar holding it makes room for
	};
	// The chips drawn while one exists form a strip `available` units wide, from where the cursor is: from the left they
	// show their labels as long as the strip holds them, the last ones are drawn as their icon alone with their label leading
	// their tooltip (probes keep the label). When even the icons do not fit, the chips that pass the strip's width go on
	// further rows under the first (one frame height and the item spacing apart; ChipStripState::Rows tells the toolbar how
	// many), so a narrow toolbar keeps every chip in reach. Which ones is decided from the previous frame's chips, so a strip
	// that changes width or chips settles in the next frame. Strips do not nest.
	class ChipStrip
	{
	public:
		ChipStrip(ChipStripState& state, float available);
		~ChipStrip();
		ChipStrip(const ChipStrip&) = delete;
		ChipStrip& operator=(const ChipStrip&) = delete;

		// For the next chip, its widths with its label and as an icon: whether it is drawn as an icon. A chip that starts a
		// row moves the cursor to that row's start.
		bool NextIsIcon(float labeledWidth, float iconWidth);
	private:
		ChipStripState& m_State;
		float m_Available;
		ImVec2 m_Start;
		size_t m_Count = 0;
		size_t m_NextRowStart = 0; // Index into m_State.RowStarts
		uint32_t m_Row = 0;
	};

	// A status pill: an icon and text in a color on a tint of that color, sized to its text in the current font. Returns
	// true when clicked (pills that lead somewhere, e.g. the errors pill opening the Console).
	bool Pill(const char* id, const char* icon, std::string_view text, const ImVec4& color, const char* tooltip = nullptr);
	// The width such a pill takes, e.g. to see whether pills fit side by side.
	float CalcPillWidth(const char* icon, std::string_view text);

	// A part of a line of text in a slot of its own. A number that changes, drawn in a slot as wide as the widest text it can
	// take (CalcDigitsWidth), keeps what follows it in place as it changes; right-aligned, its digits stay put as well.
	struct TextSlot
	{
		std::string_view Text;
		float Width = 0.0f;      // The slot's width; a longer text widens it (0: the text's own width)
		bool AlignRight = false;
		// Records where the text was drawn under this key (ItemProbe::RecordRect), so tests see a part of the line stay put.
		std::string_view ProbeKey;
	};
	// The width of `pattern` in the current font with each '0' drawn as the font's widest digit: the slot of a number that
	// shows at most that many digits ("0000" for up to 9999 frames per second, "000.0" for up to 999.9 ms). Measured with
	// every digit in turn, as digits need not all be as wide as each other.
	float CalcDigitsWidth(std::string_view pattern);
	// The slot of a whole number up to `largest` (as many digits as it has, at least one), measured as CalcDigitsWidth does.
	float CalcCountWidth(uint64_t largest);
	// What the slots take side by side.
	float CalcTextSlotsWidth(std::span<const TextSlot> slots);
	// A line of text in slots, as one item: SameLine and AlignTextToFramePadding apply to it as to ImGui::Text.
	void SlottedText(std::span<const TextSlot> slots, const ImVec4& color);
	// A pill whose text is in slots, so that a pill of changing numbers keeps one width; its icon in a slot `iconWidth` wide
	// (0: the icon's own width), centered, for a pill whose icon changes.
	bool Pill(const char* id, const char* icon, std::span<const TextSlot> slots, const ImVec4& color, const char* tooltip = nullptr,
		float iconWidth = 0.0f);
	float CalcPillWidth(const char* icon, std::span<const TextSlot> slots, float iconWidth = 0.0f);

	// Whether the last item's tooltip shows this frame (hovered for the tooltip delay, also while disabled). Widgets take
	// finished tooltips; one that takes work to write (formatted statistics) is better written only then:
	// `if (UI::IsTooltipDue()) UI::Tooltip(Describe());` after the widget.
	bool IsTooltipDue();

	// The width tooltips wrap at, in font sizes: a long one stays a readable column inside the window instead of a line that
	// runs past its edge (ImGui keeps a tooltip inside the viewport only while it is narrower than the viewport).
	inline constexpr float c_TooltipWrapInFontSizes = 35.0f;
	// The tooltip of this frame (it replaces one an earlier call of the frame showed, as ImGui::SetTooltip does): `text`,
	// wrapped at c_TooltipWrapInFontSizes. Call it while the item is hovered (IsTooltipDue). Every tooltip of the editor is
	// drawn through Tooltip, ItemTooltip or BeginTooltip (the Editor.UI.Source scan), never ImGui's own.
	void Tooltip(std::string_view text);
	// The same for a C string; a null one is empty (no tooltip), as many of the editor's optional tooltips are.
	void Tooltip(const char* text);
	// Tooltip for the last item, when it is hovered long enough for a tooltip (ImGui::SetItemTooltip's test).
	void ItemTooltip(std::string_view text);
	void ItemTooltip(const char* text);
	// A tooltip with content of its own (rows, colors), wrapping text at c_TooltipWrapInFontSizes. When it returns true, draw
	// the content and call EndTooltip.
	bool BeginTooltip();
	void EndTooltip();

	// A banner across the available width: an icon and text (wrapped) in a color on a tint of that color, e.g. the play-mode
	// notice over the Hierarchy and the Inspector. The probe records its color and text.
	void Banner(const char* id, const char* icon, std::string_view text, const ImVec4& color);

	// Text wrapped at the available width with every line centered in it, in a color (empty states: a hint under a centered
	// title). The probe records the block and its text.
	void CenteredText(const char* id, std::string_view text, const ImVec4& color);

	// A search field: a text field with a search icon as its hint and a clear button while it holds text, at the given
	// width (negative: the available width), with an optional tooltip (e.g. the search syntax). Returns true when the text
	// changed this frame (also when cleared). The probe records the field under the id. `reload`: the caller replaced `text`
	// since the last frame, and a field being typed in shows the new text instead of writing its own back over it.
	bool SearchField(const char* id, std::string& text, const char* hint = "Search", float width = -1.0f, const char* tooltip = nullptr,
		bool reload = false);

	// Rows of lists with a selection (tree nodes and selectables, e.g. the Hierarchy's). ImGui draws every hovered row in
	// ImGuiCol_HeaderHovered, selected or not, and the theme keeps that neutral so that hovering is not mistaken for
	// selecting. Between PushSelectionColors(selected) and PopSelectionColors() a selected row keeps the accent under the
	// mouse instead (ThemeColors::SelectionHovered).
	void PushSelectionColors(bool selected);
	void PopSelectionColors();

	// A collapsible section header in the SemiBold font on a raised surface (CollapsingHeader). Add
	// ImGuiTreeNodeFlags_AllowOverlap to place buttons on it. A summary of what the section holds (for sections that start
	// closed) shows at its right end in the secondary text color, cut with an ellipsis where it would reach the label; the
	// probe records it as the header's text. Returns whether the section is open.
	bool SectionHeader(const char* id, const char* label, ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen, std::string_view summary = {});

	// A heading in the SemiBold font at a size of the type scale (Title, or Display for large titles).
	void Heading(std::string_view text, TextSize size = TextSize::Title);

	// A clickable card: a raised, rounded surface with an icon, a title and a description (e.g. project templates or recent
	// projects). The size is in pixels: derive it from the font size. Returns true when clicked.
	// A picture a Card shows on its left, in place of its icon, with the title and description beside it: a texture of display
	// colors (drawn as they are), as wide as Aspect times its height. While Texture is 0 (it loads, or it failed) the card's
	// icon is drawn where the picture goes, so the card keeps its layout.
	struct CardPicture
	{
		ImTextureID Texture = 0;
		float Aspect = 16.0f / 9.0f;
	};
	bool Card(const char* id, const char* icon, std::string_view title, std::string_view description, const ImVec2& size, bool selected = false,
		const CardPicture* picture = nullptr);
	// The height a Card of this width needs to show its icon (or picture), title and description without clipping.
	float GetCardHeight(float width, bool hasIcon, std::string_view title, std::string_view description, const CardPicture* picture = nullptr);

	// Modal dialogs: OpenModal(name) once (e.g. from a menu item), then every frame BeginModal(name, ...) and, while it
	// returns true, the contents and EndModal(). The dialog is centered on the main viewport when it appears, sized to its
	// contents (moved back inside the viewport when they grow past it), and shows the title as a heading. With `open`, a
	// close button sets it to false.
	void OpenModal(const char* name);
	// Next to what the dialog is about in place of over it: at the left of the viewport when it appears, and, while `Clear`, without
	// dimming what is behind it, whose views can still be orbited, panned and zoomed (IsBesideModal).
	struct ModalAside
	{
		bool Clear = false;
	};
	bool BeginModal(const char* name, std::string_view title, bool* open = nullptr, const ModalAside* aside = nullptr);
	// Whether the mouse is over the current window, which only a Clear aside dialog keeps from it: for looking around, nothing else.
	bool IsBesideModal();
	// A modal dialog the person can resize from its edges: it opens at `size` (clamped to the viewport's work area), never
	// shrinks below `minimumSize`, and its contents fill what it has (ImGui::GetContentRegionAvail) instead of sizing it.
	bool BeginResizableModal(const char* name, std::string_view title, bool* open, const ImVec2& size, const ImVec2& minimumSize);
	void EndModal();
	// A dialog button of a uniform width (from the font, DialogButtonWidth), the primary one filled with the accent. Returns
	// true when clicked (never while disabled).
	bool DialogButton(const char* id, const char* label, bool primary = false, bool enabled = true);
	float DialogButtonWidth(const char* label);

	// A large action button with an icon and a label, left-aligned on a framed surface (filled with the accent when primary),
	// for the main actions of a page such as the launcher's. A width of 0 fits the label; a negative one fills the
	// available width. Its height is 1.6 frame heights. Returns true when clicked.
	bool ActionButton(const char* id, const char* icon, std::string_view label, const char* tooltip, const ButtonStyle& style = {}, float width = 0.0f);

	// Text that acts as a link (secondary text, underlined while hovered), with an optional icon after it, e.g. "About" in
	// a footer. Its text lines up with the line's other text (also after ImGui::AlignTextToFramePadding). Returns true when
	// clicked.
	bool LinkButton(const char* id, std::string_view label, const char* icon = nullptr, const char* tooltip = nullptr);

	// A labeled single-line text field: the label above in the caption size, the field below at the given width (negative:
	// the available width), with a hint while it is empty. Returns true when the text changed this frame. A dialog whose field
	// confirms with Enter asks ImGui::IsItemDeactivated and IsKeyPressed after it, never IsItemDeactivatedAfterEdit: Enter also
	// takes a proposed name nobody typed in. The probe records the field.
	bool TextField(const char* id, std::string_view label, std::string& value, const char* hint = nullptr, float width = -1.0f);

	// A text field whose edit is committed once, when it ends (Enter, or the field left), so that typing a name is one undo
	// step: what is typed meanwhile is kept here, and the field shows the value it is given otherwise. `id` is the field's ImGui
	// id scope and its probe key: give each item edited its own (a node's name: "AnimationGraph.Properties.<node>.Name"), so a
	// field that starts showing another item (the selection changed while typing) is a new field, and what was typed for
	// the item before is dropped instead of landing on the new one. One object serves many fields: a field left for another
	// (also one drawn before it) still commits. Draw returns true once an edit that changed the text ends, with the text in
	// outText. A multiline field is `lines` lines tall; Enter starts a new line there, and leaving the field ends the edit.
	// The width is the available width when negative.
	class CommitTextField
	{
	public:
		bool Draw(const char* id, std::string_view value, std::string& outText, float width = -1.0f, uint32_t lines = 1);
	private:
		std::string m_Key;    // The field being typed in, and its text
		std::string m_Buffer;
		std::string m_EndedKey; // A field left for another before it was drawn again in that frame, and its text
		std::string m_EndedBuffer;
		std::string m_Scratch; // The shown value of a field not being typed in
	};

	// A combo that picks a name of a list (a skeleton's joints), with a search field over it (focused when it opens) and the
	// names that hold the search text below (case ignored, drawn through a clipper). With `allowNone` a "None" item picks "".
	// Search text no name equals is offered as typed ("Use '<text>'"), so a name the list lacks can still be set; a value the
	// list lacks is shown in the warning color, with `missingTooltip`. Returns true when a name other than `value` was picked,
	// in outName. With `onlyNames` nothing but a name of the list can be picked: Enter takes the first name shown (marked while
	// something is typed), and does nothing when none matches. The width is the available width. The probe records the combo under `id` (its text: the value), the search
	// field as "<id>.Search", None as "<id>.None", the typed text's item as "<id>.Use" and each name drawn as "<id>.Item.<name>".
	bool NameCombo(const char* id, std::string_view value, std::span<const std::string> names, std::string& outName, bool allowNone = false,
		const char* missingTooltip = nullptr, bool onlyNames = false);

	// Code to copy, e.g. a command line: monospaced text on a recessed surface with a copy button at its right end, which
	// copies the code to the clipboard and shows a check mark for a moment. The text wraps at the available width.
	// Returns true when it was copied. The probe records the copy button under "<id>.Copy".
	bool CopyableCode(const char* id, std::string_view code);
	// How long the copy button shows that it copied.
	inline constexpr double c_CopiedFeedbackSeconds = 1.5;

	// A card for an entry of a list or grid, such as a recent project: a badge (initials or an icon on a tinted square)
	// at the left, then a title, a subtitle (e.g. a path, shortened at its start when it does not fit) and a dimmer detail
	// line. The size is in pixels: derive it from the font size. Returns true when clicked.
	struct EntryCardContent
	{
		std::string_view Badge;
		ImVec4 BadgeColor;
		std::string_view Title;
		std::string_view Subtitle;
		std::string_view Detail;
		// A picture of display colors in place of the badge (0: the badge), as wide as ImageAspect times its height.
		ImTextureID Image = 0;
		float ImageAspect = 16.0f / 9.0f;
	};
	bool EntryCard(const char* id, const EntryCardContent& content, const ImVec2& size);

	// The strata mark: four staggered bands graded Sandstone, Ochre, Rust and Umber (three below 24 pixels, so they stay
	// apart), on a Basalt rounded square when `tile` is set: the shapes of StrataEditor/Resources/Brand (drawn by
	// Tools/GenerateBrandAssets.py), drawn as vectors at any size. Takes a square item of `size` pixels.
	void BrandMark(float size, bool tile = true);

	// `text` shortened at its start with an ellipsis ("...rojects/Game/Game.stproj") to fit `maxWidth` in the current font.
	std::string ElideStart(std::string_view text, float maxWidth);
	// `text` shortened at its end with an ellipsis ("EnemyProjectil...") to fit `maxWidth` in the current font: names, whose
	// start says most.
	std::string ElideEnd(std::string_view text, float maxWidth);
	// `text` shortened in its middle with an ellipsis ("Walking...Left") to fit `maxWidth` in the current font: names of a
	// series, which differ at their ends (clips, numbered files).
	std::string ElideMiddle(std::string_view text, float maxWidth);
	// `text` in one or two lines of `maxWidth` in the current font, a '\n' between them: a name under a picture. It breaks where
	// a part of the name ends ("Walking_A_" "InPlace_Left") when the rest fits then; a name that needs more than two lines
	// keeps its start and its end ("Walking_A_InPl" "...trafe_Left").
	std::string WrapName(std::string_view text, float maxWidth);

	// A progress bar in the strata motif: the done share fills a recessed track with the mark's four bands (Sandstone,
	// Ochre, Rust and Umber, top to bottom), with the label centered over it. `fraction` is clamped to [0, 1]; a negative
	// width fills the available width. Frame-height tall. The probe records the label as its text.
	void StrataProgressBar(const char* id, float fraction, std::string_view label, float width = -1.0f);

	// A legend drawn over an image (no item, so it takes no input): per line a color swatch, a label and a count, the counts
	// right-aligned in a column of their own so they line up whatever the labels' lengths, then an optional note (its
	// lines as they are, longer ones than `wrapWidth` wrapped; 0 wraps none), on the overlay surface with its bottom-left
	// corner at `bottomLeft`, in the current font. The probe records each line's label and count as "<id>.Label<n>" and
	// "<id>.Count<n>" (n from 0; keep legends to a few lines), and the note as "<id>.Note".
	struct LegendLine
	{
		ImVec4 Color;
		std::string Label;
		std::string Count;
	};
	void Legend(const char* id, const ImVec2& bottomLeft, std::span<const LegendLine> lines, std::string_view note = {}, float wrapWidth = 0.0f);

	// A checkerboard of two colors in square cells of `cell` pixels, filling a rectangle of the draw list: what is under
	// something see-through.
	void Checkerboard(ImDrawList* drawList, const ImVec2& min, const ImVec2& max, float cell, const ImVec4& light, const ImVec4& dark);

	// A texture drawn into a rectangle of the draw list (no item, so it takes no input) the way its content looks: sampled
	// as the texture is set to be (Nearest keeps pixel art crisp) and shown in the display its stored layout needs
	// (GetImGuiTextureDisplay, Strata/ImGui/ImGuiRenderer.h: sRGB colors encoded for the display, one-channel grayscale
	// as gray, two-channel normal maps with their Z), through the renderer's draw callbacks. The list's later draws are
	// back to the defaults.
	void TextureImage(ImDrawList* drawList, ImTextureID texture, const TextureSpecification& specification, const ImVec2& min, const ImVec2& max);

	// Escape cancels a drag and drop of any of the editor's payloads, wherever it is over: nothing is delivered on the
	// release. Call once per frame before the panels draw.
	void CancelDragDropOnEscape();

}
