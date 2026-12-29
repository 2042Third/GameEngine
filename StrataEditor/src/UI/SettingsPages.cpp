#include "UI/SettingsPages.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorPreferences.h"
#include "Editor/ThumbnailCache.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/SettingsFieldProperty.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/ProjectSettings.h>
#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace Strata
{

	namespace
	{

		// The list of pages, in text heights.
		constexpr float c_ListWidthInFontSizes = 11.0f;

		void Caption(std::string_view text, const ImVec4& color, float width)
		{
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
			ImGui::TextUnformatted(text.data(), text.data() + text.size());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		// What a page reads its values with: the project's settings or the preferences, with the version they change with.
		struct SectionSource
		{
			const nlohmann::json* Value = nullptr; // Null: the default applies
			bool Stored = false;
			uint64_t Version = 0;
		};

		SectionSource ReadSection(const EditorContext& context, SettingsWindowKind kind, std::string_view id)
		{
			SectionSource source;
			if (kind == SettingsWindowKind::Preferences)
			{
				const EditorPreferences& preferences = context.GetPreferences();
				source.Value = preferences.FindSection(id);
				source.Stored = preferences.IsStored(id);
				source.Version = preferences.GetVersion();
			}
			else if (context.HasProject())
			{
				const ProjectSettingsValues& values = context.GetProject()->GetSettings();
				source.Value = values.FindSection(id);
				source.Stored = values.IsStored(id);
				source.Version = values.GetVersion();
			}
			return source;
		}

		// The page of a simple section: its fields in a property table, each edit running the section's command with the whole
		// value (the others as they are).
		class GenericSettingsPage final : public SettingsPage
		{
		public:
			GenericSettingsPage(const SettingsSection& section, SettingsWindowKind kind)
				: m_Section(section), m_Kind(kind)
			{
				for (const SettingsField& field : section.Fields)
					m_Properties.push_back(UI::MakeFieldProperty(field));
			}

			void Draw(EditorPanelContext& context, float width) override
			{
				Refresh(context.Context);
				const UI::ThemeColors& colors = UI::GetThemeColors();
				const std::string prefix = fmt::format("{}.{}", SettingsBrowser::GetProbePrefix(m_Kind), m_Section.Id);
				if (!m_Problem.empty())
					Caption(fmt::format("The stored value is not used (its default applies until it is changed): {}", m_Problem), colors.Warning, width);

				std::optional<size_t> edited;
				if (UI::BeginPropertyTable("Fields"))
				{
					for (size_t index = 0; index < m_Section.Fields.size(); index++)
					{
						const std::string probe = fmt::format("{}.{}", prefix, m_Section.Fields[index].Name);
						UI::PropertyLabel(m_Properties[index].DisplayName, m_Properties[index].Tooltip, probe);
						PropertyWidgetOptions options;
						options.ProbeKey = probe;
						ImGui::PushID(static_cast<int>(index));
						const PropertyEditResult result = DrawPropertyWidget(m_Properties[index], m_Values[index], *context.Context.GetActiveScene(), options);
						ImGui::PopID();
						// A drag or a text edit shows its value as it goes and runs the command once, when it ends.
						if (result.Finished && !result.Cancelled)
							edited = index;
					}
					UI::EndPropertyTable();
				}
				if (edited)
				{
					nlohmann::json value = m_Value;
					value[m_Section.Fields[*edited].Name] = UI::PropertyToFieldValue(m_Section.Fields[*edited], m_Properties[*edited], m_Values[*edited]);
					Apply(context, { { "section", m_Section.Id }, { "value", std::move(value) } });
				}

				ImGui::Spacing();
				if (UI::DialogButton(fmt::format("{}.Reset", prefix).c_str(), "Reset to Defaults", false, m_Stored))
					Apply(context, { { "section", m_Section.Id }, { "reset", true } });
			}
		private:
			void Refresh(const EditorContext& context)
			{
				const SectionSource source = ReadSection(context, m_Kind, m_Section.Id);
				if (m_Version && *m_Version == source.Version)
					return;
				m_Version = source.Version;
				m_Stored = source.Stored;
				m_Value = source.Value ? *source.Value : m_Section.GetDefault();
				m_Problem.clear();
				if (source.Stored && !source.Value)
					m_Problem = FindProblem(context);
				m_Values.clear();
				for (size_t index = 0; index < m_Section.Fields.size(); index++)
				{
					const nlohmann::json* member = JsonUtils::Find(m_Value, m_Section.Fields[index].Name);
					m_Values.push_back(UI::FieldToPropertyValue(m_Section.Fields[index], m_Properties[index], member ? *member : m_Section.Fields[index].Default));
				}
			}

			// Why the stored value is refused (read when the values change, not per frame).
			std::string FindProblem(const EditorContext& context) const
			{
				if (m_Kind == SettingsWindowKind::Preferences)
					return context.GetPreferences().FindProblem(m_Section.Id).value_or(std::string());
				const nlohmann::json entry = context.GetProject()->GetSettings().GetStoredEntry(m_Section.Id);
				std::string error;
				if (entry.is_object() && entry.contains("Value") && entry.contains("Version") && entry["Version"].is_number_unsigned())
					m_Section.Validate(entry["Value"], entry["Version"].get<uint32_t>(), &error);
				return error;
			}

			void Apply(EditorPanelContext& context, const nlohmann::json& parameters)
			{
				const char* command = m_Kind == SettingsWindowKind::Project ? "project.setSettings" : "preferences.set";
				RunEditorCommand(context.Context, context.Commands, command, parameters);
				// Read again: the value the command applied, or the one that stayed when it refused.
				m_Version.reset();
			}
		private:
			const SettingsSection& m_Section;
			SettingsWindowKind m_Kind;
			std::vector<PropertyInfo> m_Properties;
			std::vector<PropertyValue> m_Values; // One per field, as the widgets edit them
			nlohmann::json m_Value;              // The section's value they were read from
			std::optional<uint64_t> m_Version;   // Of the values m_Value was read from
			bool m_Stored = false;
			std::string m_Problem;
		};

		// The project's own fields: the scene the game starts with and the one it plays while that loads, and the game's identity
		// (project.setGameInfo).
		class GameSettingsPage final : public SettingsPage
		{
		public:
			GameSettingsPage()
			{
				m_StartScene.Name = "StartScene";
				m_StartScene.DisplayName = "Start Scene";
				m_StartScene.Tooltip = "The scene the game starts with (project.setStartScene)";
				m_StartScene.Type = PropertyType::Asset;
				m_StartScene.AssetFilter = AssetType::Scene;
				m_LoadingScene = m_StartScene;
				m_LoadingScene.Name = "LoadingScene";
				m_LoadingScene.DisplayName = "Loading Scene";
				m_LoadingScene.Tooltip = "A scene the exported game plays while its start scene loads; none: a cleared frame meanwhile "
					"(project.setExportSettings)";

				const auto text = [](const char* name, const char* parameter, const char* displayName, const char* tooltip)
				{
					TextField field;
					field.Property.Name = name;
					field.Property.DisplayName = displayName;
					field.Property.Tooltip = tooltip;
					field.Property.Type = PropertyType::String;
					field.Parameter = parameter;
					return field;
				};
				m_TextFields = { {
					text("Title", "title", "Title", "The exported game's window title, also in its log and dialogs; empty: the project's name"),
					text("Version", "version", "Version", "One to four whole numbers separated by dots, such as 1.0.0"),
					text("Company", "company", "Company", "Who makes the game (optional)"),
					text("Copyright", "copyright", "Copyright", "The copyright line, such as (c) 2026 Studio (optional)") } };
				m_Icon.Name = "Icon";
				m_Icon.DisplayName = "Icon";
				m_Icon.Tooltip = "A texture of the project whose PNG, JPEG, TGA or BMP image becomes the exported game's icon, at least 256 x "
					"256 pixels; none: what the platform gives the game (on Windows, the runtime's strata mark)";
				m_Icon.Type = PropertyType::Asset;
				m_Icon.AssetFilter = AssetType::Texture;
			}

			void Draw(EditorPanelContext& context, float width) override
			{
				EditorContext& editor = context.Context;
				if (!editor.HasProject())
					return;
				const ProjectConfig& config = editor.GetProject()->GetConfig();
				// The text fields keep what is typed until the edit ends; they read the project again when its values changed (an
				// agent's command, an undo) or a command refused what was typed.
				if (!m_Shown || *m_Shown != config.Game)
				{
					m_Shown = config.Game;
					const std::string* values[] = { &config.Game.Title, &config.Game.Version, &config.Game.Company, &config.Game.Copyright };
					for (size_t index = 0; index < m_TextFields.size(); index++)
						m_TextFields[index].Value = *values[index];
				}
				PropertyValue startScene = config.StartScene;
				PropertyValue loadingScene = config.Export.LoadingScene;
				PropertyValue icon = config.Game.Icon;
				Scene& scene = *editor.GetActiveScene();
				if (UI::BeginPropertyTable("Game"))
				{
					UI::PropertyLabel("Project Name", "What the project is called: its file, the exported game and the folder its players' saves go into "
						"(project.rename)", "ProjectSettings.Game.Name");
					DrawName(context, config.Name);
					UI::PropertyLabel(m_StartScene.DisplayName, m_StartScene.Tooltip, "ProjectSettings.Game.StartScene");
					PropertyWidgetOptions options;
					options.ProbeKey = "ProjectSettings.Game.StartScene";
					const bool startChanged = DrawPropertyWidget(m_StartScene, startScene, scene, options).Changed;
					UI::PropertyLabel(m_LoadingScene.DisplayName, m_LoadingScene.Tooltip, "ProjectSettings.Game.LoadingScene");
					options.ProbeKey = "ProjectSettings.Game.LoadingScene";
					const bool loadingChanged = DrawPropertyWidget(m_LoadingScene, loadingScene, scene, options).Changed;

					std::optional<size_t> edited;
					for (size_t index = 0; index < m_TextFields.size(); index++)
					{
						TextField& field = m_TextFields[index];
						const std::string probe = fmt::format("ProjectSettings.Game.{}", field.Property.Name);
						UI::PropertyLabel(field.Property.DisplayName, field.Property.Tooltip, probe);
						options.ProbeKey = probe;
						// Without a title the game shows the project's name.
						options.TextHint = &field == &m_TextFields.front() ? std::string_view(config.Name) : std::string_view();
						ImGui::PushID(static_cast<int>(index));
						if (DrawPropertyWidget(field.Property, field.Value, scene, options).Finished)
							edited = index;
						ImGui::PopID();
					}
					UI::PropertyLabel(m_Icon.DisplayName, m_Icon.Tooltip, "ProjectSettings.Game.Icon");
					options.ProbeKey = "ProjectSettings.Game.Icon";
					const bool iconChanged = DrawPropertyWidget(m_Icon, icon, scene, options).Changed;
					DrawIconPreview(editor, config.Game.Icon);
					UI::EndPropertyTable();

					// A game needs a start scene: the picker's None changes nothing.
					const UUID start = std::get<UUID>(startScene);
					if (startChanged && start.IsValid())
						RunEditorCommand(editor, context.Commands, "project.setStartScene", { { "scene", UUIDToJson(start) } });
					const UUID loading = std::get<UUID>(loadingScene);
					if (loadingChanged)
					{
						RunEditorCommand(editor, context.Commands, "project.setExportSettings",
							{ { "loadingScene", loading.IsValid() ? UUIDToJson(loading) : nlohmann::json(nullptr) } });
					}
					if (edited)
					{
						const TextField& field = m_TextFields[*edited];
						RunEditorCommand(editor, context.Commands, "project.setGameInfo", { { field.Parameter, std::get<std::string>(field.Value) } });
						// Read again: what the command set, or what stayed when it refused the text.
						m_Shown.reset();
					}
					const UUID iconHandle = std::get<UUID>(icon);
					if (iconChanged)
					{
						RunEditorCommand(editor, context.Commands, "project.setGameInfo",
							{ { "icon", iconHandle.IsValid() ? UUIDToJson(iconHandle) : nlohmann::json(nullptr) } });
					}
				}
				ImGui::Spacing();
				Caption("The game's start scene opens first when the project opens and when the exported game starts. The loading scene "
					"plays while the start scene loads in the exported game. Exported games show the title, the version and the icon; the "
					"project's name is their file's, and names the folder their saves and logs go into.", UI::GetThemeColors().TextSecondary, width);
			}
		private:
			struct TextField
			{
				PropertyInfo Property;
				const char* Parameter = nullptr; // Of project.setGameInfo
				PropertyValue Value = std::string();
			};

			// The project's name, which a dialog changes: it renames files, and says what follows the name and what does not.
			void DrawName(EditorPanelContext& context, const std::string& name)
			{
				const char* rename = "Rename...";
				const float buttonWidth = UI::DialogButtonWidth(rename);
				const float textWidth = std::max(ImGui::GetContentRegionAvail().x - buttonWidth - ImGui::GetStyle().ItemSpacing.x, 0.0f);
				const std::string shown = UI::ElideEnd(name, textWidth);
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted(shown.c_str(), shown.c_str() + shown.size());
				if (shown != name)
					UI::ItemTooltip(name);
				UI::ItemProbe::Record("ProjectSettings.Game.Name", true, 0, name);
				ImGui::SameLine();
				ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(ImGui::GetContentRegionAvail().x - buttonWidth, 0.0f));
				if (UI::DialogButton("ProjectSettings.Game.Rename", rename, false, context.Shell != nullptr))
					context.Shell->ShowRenameProjectDialog();
			}

			// The icon's thumbnail under its picker, while one is set.
			void DrawIconPreview(EditorContext& editor, AssetHandle icon)
			{
				if (!icon.IsValid())
					return;
				const UI::ThemeColors& colors = UI::GetThemeColors();
				ThumbnailCache* thumbnails = editor.GetThumbnails();
				nvrhi::ITexture* thumbnail = thumbnails ? thumbnails->Request(icon) : nullptr;
				const float side = std::round(ImGui::GetFontSize() * c_IconPreviewInFontSizes);
				const ImVec2 min(std::round(ImGui::GetCursorScreenPos().x), std::round(ImGui::GetCursorScreenPos().y));
				const ImVec2 max(min.x + side, min.y + side);
				ImGui::Dummy(ImVec2(side, side));
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				drawList->AddRectFilled(min, max, ImGui::GetColorU32(colors.Chrome));
				// Display colors, drawn as they are (ImGuiTextureDisplay::Direct).
				if (thumbnail)
					drawList->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(thumbnail)), min, max);
				drawList->AddRect(min, max, ImGui::GetColorU32(colors.Border));
				UI::ItemProbe::RecordRect("ProjectSettings.Game.IconPreview", min, max, thumbnail != nullptr);
			}
		private:
			// The icon's preview, in text heights.
			static constexpr float c_IconPreviewInFontSizes = 4.0f;

			PropertyInfo m_StartScene;
			PropertyInfo m_LoadingScene;
			std::array<TextField, 4> m_TextFields;
			PropertyInfo m_Icon;
			std::optional<ProjectGameInfo> m_Shown; // The values the text fields were read from
		};

		// What pruned exports keep although no scene uses it: Export.AlwaysInclude.
		class ExportSettingsPage final : public SettingsPage
		{
		public:
			void Draw(EditorPanelContext& context, float width) override
			{
				EditorContext& editor = context.Context;
				if (!editor.HasProject())
					return;
				const UI::ThemeColors& colors = UI::GetThemeColors();
				const std::vector<std::string>& included = editor.GetProject()->GetConfig().Export.AlwaysInclude;
				Caption("Pruned exports pack only what the scenes use. Assets and folders listed here go in too, with what they use: assets "
					"scripts load by path.", colors.TextSecondary, width);
				ImGui::Spacing();
				std::optional<size_t> removed;
				for (size_t index = 0; index < included.size(); index++)
				{
					ImGui::PushID(static_cast<int>(index));
					if (UI::IconButton("Remove", Icons::X, "Remove from the list"))
						removed = index;
					UI::ItemProbe::Record(UI::NumberedProbeKey("ProjectSettings.Export.Remove.", index));
					ImGui::SameLine();
					ImGui::AlignTextToFramePadding();
					ImGui::TextUnformatted(included[index].c_str());
					UI::ItemProbe::Record(UI::NumberedProbeKey("ProjectSettings.Export.AlwaysInclude.", index), true, 0, included[index]);
					ImGui::PopID();
				}
				if (included.empty())
					Caption("Nothing is listed.", colors.TextDisabled, width);
				ImGui::Spacing();
				const float addWidth = UI::DialogButtonWidth("Add");
				UI::TextField("ProjectSettings.Export.Path", "Asset or folder", m_Path, "Prefabs/Enemy.stprefab",
					std::max(width - addWidth - ImGui::GetStyle().ItemSpacing.x, 1.0f));
				const bool submitted = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
				ImGui::SameLine();
				const bool add = UI::DialogButton("ProjectSettings.Export.Add", "Add", false, !m_Path.empty()) || (submitted && !m_Path.empty());

				std::optional<std::vector<std::string>> list;
				if (removed)
				{
					list = included;
					list->erase(list->begin() + static_cast<std::ptrdiff_t>(*removed));
				}
				else if (add)
				{
					list = included;
					list->push_back(m_Path);
				}
				// The command checks each path (an asset or a folder of assets); a refused one stays in the field.
				if (list && !RunEditorCommand(editor, context.Commands, "project.setExportSettings", { { "alwaysInclude", *list } }).is_null() && add)
					m_Path.clear();
			}
		private:
			std::string m_Path;
		};

	}

	////////////////////////////////////////////////////////////////////////////////
	// EditorSettingsPageRegistry
	////////////////////////////////////////////////////////////////////////////////

	bool EditorSettingsPageRegistry::Register(std::string sectionId, Factory create)
	{
		if (!create || sectionId.empty())
		{
			ST_ERROR("A settings page needs a section id and a factory ('{}')", sectionId);
			return false;
		}
		if (m_Factories.contains(sectionId))
		{
			ST_ERROR("The settings section '{}' has a page already", sectionId);
			return false;
		}
		m_Factories.emplace(std::move(sectionId), std::move(create));
		return true;
	}

	bool EditorSettingsPageRegistry::Has(std::string_view sectionId) const
	{
		return m_Factories.find(sectionId) != m_Factories.end();
	}

	Scope<SettingsPage> EditorSettingsPageRegistry::CreatePage(EditorContext& context, const SettingsSection& section, SettingsWindowKind window) const
	{
		if (const auto it = m_Factories.find(section.Id); it != m_Factories.end())
			return it->second(context, section, window);
		if (section.IsSimple())
			return CreateScope<GenericSettingsPage>(section, window);
		return nullptr;
	}

	////////////////////////////////////////////////////////////////////////////////
	// SettingsBrowser
	////////////////////////////////////////////////////////////////////////////////

	SettingsBrowser::SettingsBrowser(SettingsWindowKind kind)
		: m_Kind(kind)
	{
	}

	SettingsBrowser::~SettingsBrowser() = default;

	const char* SettingsBrowser::GetProbePrefix(SettingsWindowKind kind)
	{
		return kind == SettingsWindowKind::Project ? "ProjectSettings" : "Preferences";
	}

	void SettingsBrowser::Select(std::string id, std::string field)
	{
		m_Selected = std::move(id);
		m_ShowField = std::move(field);
	}

	void SettingsBrowser::BuildEntries(const SettingsRegistry& registry)
	{
		m_Registry = &registry;
		m_Entries.clear();
		if (m_Kind == SettingsWindowKind::Project)
		{
			m_Entries.push_back({ c_GamePage, "Game", "Project", "The project's name, the scene the game starts with, the one it plays while that "
				"loads, and the game's title, version, company and icon.", {}, {}, nullptr });
			m_Entries.push_back({ c_ExportPage, "Export", "Project", "What pruned exports keep although no scene uses it.", {}, {}, nullptr });
		}
		const SettingsScope scope = m_Kind == SettingsWindowKind::Project ? SettingsScope::Project : SettingsScope::User;
		// Grouped by category, the categories in the order their first section registered.
		std::vector<std::string> categories;
		for (const SettingsSection& section : registry.GetAll())
		{
			if (section.Scope == scope && std::find(categories.begin(), categories.end(), section.Category) == categories.end())
				categories.push_back(section.Category);
		}
		for (const std::string& category : categories)
		{
			for (const SettingsSection& section : registry.GetAll())
			{
				if (section.Scope == scope && section.Category == category)
					m_Entries.push_back({ section.Id, section.Title, section.Category, section.Description, {}, {}, &section });
			}
		}
		for (Entry& entry : m_Entries)
		{
			entry.SearchText = StringUtils::ToLower(fmt::format("{} {}", entry.Title, entry.Category));
			entry.Descriptions = StringUtils::ToLower(entry.Description);
			if (entry.Section)
			{
				for (const SettingsField& field : entry.Section->Fields)
				{
					entry.SearchText += " " + StringUtils::ToLower(field.Title);
					entry.Descriptions += " " + StringUtils::ToLower(field.Description);
				}
			}
		}
	}

	void SettingsBrowser::Draw(EditorPanelContext& context, const EditorSettingsPageRegistry& pages, const ImVec2& size)
	{
		const SettingsRegistry& registry = context.Context.GetSettingsRegistry();
		if (m_Registry != &registry)
			BuildEntries(registry);
		if (m_Entries.empty())
		{
			Caption("Nothing to set: no module registered settings of this kind.", UI::GetThemeColors().TextSecondary, size.x);
			return;
		}
		if (std::none_of(m_Entries.begin(), m_Entries.end(), [this](const Entry& entry) { return entry.Id == m_Selected; }))
			m_Selected = m_Entries.front().Id;

		DrawList(size.y);
		ImGui::SameLine();
		const ImGuiStyle& style = ImGui::GetStyle();
		// Sized explicitly: the Preferences dialog sizes itself to its content.
		const float pageWidth = std::max(size.x - ImGui::GetFontSize() * c_ListWidthInFontSizes - style.ItemSpacing.x, 1.0f);
		if (ImGui::BeginChild("##Page", ImVec2(pageWidth, size.y), ImGuiChildFlags_AlwaysUseWindowPadding))
		{
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, style.ItemSpacing.y * 1.5f));
			DrawPage(context, pages);
			ImGui::PopStyleVar();
		}
		ImGui::EndChild();
	}

	std::string SettingsBrowser::FindField(const Entry& entry, const std::string& search)
	{
		if (!entry.Section)
			return {};
		const std::vector<SettingsField>& fields = entry.Section->Fields;
		auto found = std::find_if(fields.begin(), fields.end(), [&search](const SettingsField& field) { return StringUtils::ToLower(field.Title).find(search) != std::string::npos; });
		if (found == fields.end())
			found = std::find_if(fields.begin(), fields.end(), [&search](const SettingsField& field) { return StringUtils::ToLower(field.Description).find(search) != std::string::npos; });
		return found != fields.end() ? found->Name : std::string();
	}

	void SettingsBrowser::DrawList(float height)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const char* prefix = GetProbePrefix(m_Kind);
		const float width = ImGui::GetFontSize() * c_ListWidthInFontSizes;
		if (ImGui::BeginChild("##Pages", ImVec2(width, height), ImGuiChildFlags_None))
		{
			const std::string field = fmt::format("{}.Search", prefix);
			ImGui::PushID(field.c_str());
			const bool typing = ImGui::GetActiveID() == ImGui::GetID("##Search");
			ImGui::PopID();
			UI::SearchField(field.c_str(), m_Search, "Search", -1.0f);
			const std::string search = StringUtils::ToLower(m_Search);
			// Enter opens the first page found, as in the other searches.
			bool opens = typing && !search.empty() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
			// The names first; words only the explanations use ("ray tracing") find their pages while no name has them.
			const bool named = std::any_of(m_Entries.begin(), m_Entries.end(), [&search](const Entry& entry) { return entry.SearchText.find(search) != std::string::npos; });
			const std::string* category = nullptr;
			for (const Entry& entry : m_Entries)
			{
				if ((named ? entry.SearchText : entry.Descriptions).find(search) == std::string::npos)
					continue;
				if (!category || *category != entry.Category)
				{
					category = &entry.Category;
					ImGui::Spacing();
					ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
					ImGui::TextUnformatted(entry.Category.c_str());
					ImGui::PopStyleColor();
				}
				const bool selected = entry.Id == m_Selected;
				ImGui::PushID(entry.Id.c_str());
				UI::PushSelectionColors(selected);
				if (ImGui::Selectable(entry.Title.c_str(), selected, ImGuiSelectableFlags_NoAutoClosePopups) || opens)
				{
					m_Selected = entry.Id;
					m_ShowField = search.empty() ? std::string() : FindField(entry, search);
					opens = false;
				}
				UI::PopSelectionColors();
				ImGui::PopID();
				UI::ItemProbe::Record(fmt::format("{}.Page.{}", prefix, entry.Id), true, 0, entry.Title);
			}
			if (!category)
			{
				const std::string nothing = fmt::format("No setting is called \"{}\"", m_Search);
				ImGui::Spacing();
				Caption(nothing, colors.TextSecondary, ImGui::GetContentRegionAvail().x);
				UI::ItemProbe::Record(fmt::format("{}.NothingFound", prefix), true, 0, nothing);
			}
		}
		ImGui::EndChild();
	}

	void SettingsBrowser::DrawPage(EditorPanelContext& context, const EditorSettingsPageRegistry& pages)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const auto entry = std::find_if(m_Entries.begin(), m_Entries.end(), [this](const Entry& candidate) { return candidate.Id == m_Selected; });
		if (entry == m_Entries.end())
			return;
		const uint64_t generation = context.Context.GetProjectGeneration();
		if (!m_Page || m_PageId != entry->Id || m_PageGeneration != generation)
		{
			m_PageId = entry->Id;
			m_PageGeneration = generation;
			if (entry->Id == c_GamePage)
				m_Page = CreateScope<GameSettingsPage>();
			else if (entry->Id == c_ExportPage)
				m_Page = CreateScope<ExportSettingsPage>();
			else
				m_Page = pages.CreatePage(context.Context, *entry->Section, m_Kind);
		}
		if (m_Page && !m_ShowField.empty())
			m_Page->ShowField(m_ShowField);
		m_ShowField.clear();

		const float width = ImGui::GetContentRegionAvail().x;
		UI::Heading(entry->Title);
		UI::ItemProbe::Record(fmt::format("{}.Title", GetProbePrefix(m_Kind)), true, 0, entry->Title);
		if (!m_Page || !m_Page->HasIntroduction())
		{
			Caption(entry->Description, colors.TextSecondary, width);
			UI::ItemProbe::Record(fmt::format("{}.Description", GetProbePrefix(m_Kind)), true, 0, entry->Description);
		}
		ImGui::Spacing();
		if (m_Kind == SettingsWindowKind::Project && !context.Context.HasProject())
		{
			Caption("No project is open: project settings belong to a project.", colors.TextSecondary, width);
			return;
		}
		if (!m_Page)
		{
			Caption("This section has no page in this editor: set it with project.setSettings or preferences.set.", colors.Warning, width);
			return;
		}
		ImGui::PushID(entry->Id.c_str());
		m_Page->Draw(context, width);
		ImGui::PopID();
	}

}
