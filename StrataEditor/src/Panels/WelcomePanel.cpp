#include "Panels/WelcomePanel.h"

#include "Editor/DisplayImage.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorPreferences.h"
#include "Editor/ProjectTemplates.h"
#include "Editor/ProjectThumbnail.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/TextFormat.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Core/Version.h>
#include <Strata/Renderer/ImageReader.h>
#include <Strata/Renderer/Renderer.h>

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iterator>
#include <optional>
#include <string_view>

namespace Strata
{

	namespace
	{

		// Proportions, in text heights.
		constexpr float c_SidebarWidthInFontSizes = 19.0f;
		constexpr float c_SidebarPaddingInFontSizes = 1.6f;
		constexpr float c_MainPaddingInFontSizes = 2.2f;
		constexpr float c_MarkSizeInFontSizes = 2.6f;
		constexpr float c_SectionGapInFontSizes = 1.6f;
		// The content's grid: columns at least this wide.
		constexpr float c_ColumnMinWidthInFontSizes = 18.0f;
		constexpr float c_RecentCardHeightInFontSizes = 4.6f;
		constexpr float c_SearchWidthInFontSizes = 14.0f;
		constexpr float c_EmptyStateWidthInFontSizes = 40.0f;
		constexpr float c_ContentMaxWidthInFontSizes = 96.0f;
		constexpr float c_HeroHeightInFontSizes = 9.0f;
		constexpr float c_HeroTextWidthInFontSizes = 34.0f;
		// The strata of the hero are a little quieter than the mark.
		constexpr float c_HeroBandAlpha = 0.8f;
		constexpr float c_FooterHeightInFrames = 1.5f;

		// Badges cycle through the mark's warm tones and two cool ones, by name, so a project keeps its color.
		ImVec4 GetBadgeColor(std::string_view name)
		{
			const UI::ThemePalette& palette = UI::GetThemePalette();
			const ImVec4 colors[] = { palette.Ochre, palette.Azurite, palette.Sandstone, palette.Malachite, palette.Rust };
			uint32_t hash = 2166136261u; // FNV-1a: the same on every platform and run
			for (const char character : name)
				hash = (hash ^ static_cast<uint8_t>(character)) * 16777619u;
			return colors[hash % std::size(colors)];
		}

		int64_t GetUnixTime()
		{
			return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		}

		void WrappedText(std::string_view text, const ImVec4& color, float wrapWidth = 0.0f)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::PushTextWrapPos(wrapWidth > 0.0f ? ImGui::GetCursorPosX() + wrapWidth : 0.0f);
			ImGui::TextUnformatted(text.data(), text.data() + text.size());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
		}

		// A region of the launcher: a child window with its own surface and padding.
		bool BeginRegion(const char* id, const ImVec2& size, const ImVec4& background, const ImVec2& padding, ImGuiWindowFlags flags = ImGuiWindowFlags_None,
			ImGuiChildFlags childFlags = ImGuiChildFlags_None)
		{
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
			ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
			const bool visible = ImGui::BeginChild(id, size, childFlags | ImGuiChildFlags_AlwaysUseWindowPadding, flags);
			ImGui::PopStyleColor();
			ImGui::PopStyleVar();
			return visible;
		}

	}

	std::string WelcomePanel::GetAgentCommandLine(const std::filesystem::path& cliExecutable)
	{
		return "claude mcp add strata -- \"" + UI::DisplayPath(cliExecutable) + "\" mcp";
	}

	EditorPanelWindowOptions WelcomePanel::GetWindowOptions(EditorPanelContext&)
	{
		// The regions scroll on their own; the launcher itself fills the window exactly.
		EditorPanelWindowOptions options;
		options.Flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
		return options;
	}

	namespace
	{

		// Cards in rows over the grid: as few rows as its columns allow, balanced (five cards in four columns: three and two,
		// not four and one), each row stretched over the grid's width so that every row ends at its right edge.
		size_t GetCardsPerRow(size_t count, size_t columns)
		{
			columns = std::max<size_t>(columns, 1);
			const size_t rows = std::max<size_t>((count + columns - 1) / columns, 1);
			return std::max<size_t>((count + rows - 1) / rows, 1);
		}

		float GetCardWidth(size_t index, size_t count, size_t perRow, float width, float gap)
		{
			const size_t rowStart = index - index % perRow;
			const float inRow = static_cast<float>(std::min(perRow, count - rowStart));
			const float cardWidth = std::floor((width - gap * (inRow - 1.0f)) / inRow);
			// The last card of the row takes what rounding left, so the row ends exactly at the grid's right edge.
			const bool last = index + 1 == count || (index + 1) % perRow == 0;
			return last ? width - (cardWidth + gap) * (inRow - 1.0f) : cardWidth;
		}

	}

	struct WelcomePanel::CardImageLoad
	{
		std::atomic<bool> Done = false;
		std::optional<ReadbackImage> Image;
	};

	bool WelcomePanel::MatchesSearch(const RecentProject& project, std::string_view search)
	{
		const std::string name = StringUtils::ToLower(project.Name);
		const std::string path = StringUtils::ToLower(FileSystem::ToUTF8(project.Path));
		const std::string words = StringUtils::ToLower(search);
		size_t start = 0;
		while (start < words.size())
		{
			const size_t end = std::min(words.find(' ', start), words.size());
			const std::string_view word = std::string_view(words).substr(start, end - start);
			if (!word.empty() && name.find(word) == std::string::npos && path.find(word) == std::string::npos)
				return false;
			start = end + 1;
		}
		return true;
	}

	nvrhi::ITexture* WelcomePanel::GetCardImage(const std::filesystem::path& projectFile)
	{
		return GetImage(ProjectThumbnail::GetFile(projectFile.parent_path()));
	}

	nvrhi::ITexture* WelcomePanel::GetSampleImage(const std::filesystem::path& picture)
	{
		return picture.empty() ? nullptr : GetImage(picture);
	}

	nvrhi::ITexture* WelcomePanel::GetImage(const std::filesystem::path& file)
	{
		if (!Renderer::IsInitialized())
			return nullptr;
		CardImage& image = m_CardImages[FileSystem::ToUTF8(file)];
		if (image.Texture)
			return image.Texture;
		if (!image.Load)
		{
			image.Load = CreateRef<CardImageLoad>();
			JobSystem::SubmitIO([load = image.Load, file]()
			{
				if (FileSystem::IsRegularFile(file))
				{
					if (const std::optional<std::vector<uint8_t>> png = FileSystem::ReadBytes(file))
						load->Image = ImageReader::DecodeRGBA8(*png);
				}
				load->Done.store(true, std::memory_order_release);
			}, JobPriority::Low);
			return nullptr;
		}
		if (!image.Load->Done.load(std::memory_order_acquire) || !image.Load->Image)
			return nullptr;
		if (!m_UploadCommands)
			m_UploadCommands = Renderer::GetDevice()->createCommandList();
		m_UploadCommands->open();
		image.Texture = DisplayImage::Upload(m_UploadCommands, image.Load->Image->Width, image.Load->Image->Height, image.Load->Image->Pixels, "ProjectThumbnail");
		m_UploadCommands->close();
		Renderer::GetDevice()->executeCommandList(m_UploadCommands);
		image.Load->Image.reset(); // Uploaded, or not to be tried again
		return image.Texture;
	}

	void WelcomePanel::OnHidden(EditorPanelContext& context)
	{
		m_Visible = false;
		m_Error.clear();
		// The pictures are read again when the launcher shows: the project that was open has a new one after a save.
		std::vector<nvrhi::ResourceHandle> textures;
		for (auto& [file, image] : m_CardImages)
		{
			if (image.Texture)
				textures.push_back(image.Texture);
		}
		m_CardImages.clear();
		if (!textures.empty())
			Renderer::ReleaseDeferred(std::move(textures));
		// A read under way still lands: the list is current when the launcher shows again.
		PollRefresh(context);
	}

	void WelcomePanel::ShowError(std::string message)
	{
		m_Error = std::move(message);
	}

	void WelcomePanel::Refresh(EditorPanelContext& context)
	{
		m_RefreshedAt = ImGui::GetTime();
		ReadStarters(context);

		// Other editors of the user may have changed the list, and projects may have been deleted or gone out of reach (a
		// network share, a drive): the file and the projects are looked at on an I/O thread, since a path out of reach can
		// take seconds to answer. One read at a time; until it lands, the cards show what is known.
		if (m_RefreshJob.IsValid() && !m_RefreshJob.IsComplete())
			return;
		const RecentProjects& recent = context.Context.GetRecentProjects();
		std::vector<std::filesystem::path> known;
		for (const RecentProject& project : recent.GetAllProjects())
			known.push_back(project.Path);
		Ref<RefreshResult> result = CreateRef<RefreshResult>();
		result->ChangeCount = recent.GetChangeCount();
		m_RefreshResult = result;
		m_RefreshJob = JobSystem::SubmitIO([result, file = recent.GetFile(), known = std::move(known)]() mutable
		{
			result->File = RecentProjects::ReadFile(file);
			if (result->File.Projects)
			{
				for (const RecentProject& project : *result->File.Projects)
				{
					if (std::find(known.begin(), known.end(), project.Path) == known.end())
						known.push_back(project.Path);
				}
			}
			result->Check = RecentProjects::CheckProjects(known);
		}, JobPriority::Low);
	}

	void WelcomePanel::PollRefresh(EditorPanelContext& context)
	{
		if (!m_RefreshResult || !m_RefreshJob.IsComplete())
			return;
		const Ref<RefreshResult> result = std::move(m_RefreshResult);
		m_RefreshResult = nullptr;
		m_RefreshJob = JobHandle();

		RecentProjects& recent = context.Context.GetRecentProjects();
		m_MissingProjects = std::move(result->Check.Missing);
		if (result->ChangeCount == recent.GetChangeCount())
		{
			recent.ApplyFile(result->File);
			// Deleted projects leave the list for good; those out of reach stay on it, hidden until they are back.
			recent.Forget(result->Check.Gone);
		}
		else
		{
			// The list changed while the file was read (a project opened): the read may predate that, so read again.
			m_RefreshedAt = 0.0;
		}
		UpdateRecentProjects(recent);
	}

	bool WelcomePanel::IsKnownMissing(const std::filesystem::path& projectFile) const
	{
		return std::find(m_MissingProjects.begin(), m_MissingProjects.end(), projectFile) != m_MissingProjects.end();
	}

	void WelcomePanel::UpdateRecentProjects(const RecentProjects& recent)
	{
		m_RecentProjects.clear();
		for (const RecentProject& project : recent.GetAllProjects())
		{
			if (std::find(m_MissingProjects.begin(), m_MissingProjects.end(), project.Path) == m_MissingProjects.end())
				m_RecentProjects.push_back(project);
		}
	}

	void WelcomePanel::ReadStarters(EditorPanelContext& context)
	{
		// What new projects can start from: read once, they do not change while the editor runs.
		if (!m_StartersRead)
		{
			m_StartersRead = true;
			const EditorCommandResult templates = context.Commands.Execute(context.Context, "project.templates", nlohmann::json::object(), CommandOrigin { CommandSource::UI });
			if (templates.Success && templates.Value.contains("templates"))
			{
				for (const nlohmann::json& entry : templates.Value["templates"])
					m_Templates.push_back({ entry.value("id", ""), entry.value("name", ""), entry.value("description", "") });
				// The lit template first, as in the New Project dialog.
				std::stable_partition(m_Templates.begin(), m_Templates.end(), [](const Starter& starter) { return starter.Id == ProjectTemplates::c_Basic3D; });
			}
			const EditorCommandResult samples = context.Commands.Execute(context.Context, "project.samples", nlohmann::json::object(), CommandOrigin { CommandSource::UI });
			if (samples.Success && samples.Value.contains("samples"))
			{
				for (const nlohmann::json& entry : samples.Value["samples"])
				{
					const nlohmann::json picture = entry.value("picture", nlohmann::json());
					m_Samples.push_back({ entry.value("id", ""), entry.value("name", ""), entry.value("description", ""),
						picture.is_string() ? FileSystem::FromUTF8(picture.get<std::string>()) : std::filesystem::path() });
				}
			}
			else
			{
				// An editor without its samples (e.g. copied without them) still offers the templates.
				ST_WARN("No samples to offer: {}", samples.Error);
			}
		}
	}

	void WelcomePanel::OnImGuiRender(EditorPanelContext& context)
	{
		// Shown again: the list as known at once (the projects of this session included), then read anew.
		if (!m_Visible)
			UpdateRecentProjects(context.Context.GetRecentProjects());
		if (!m_Visible || ImGui::GetTime() - m_RefreshedAt > c_RefreshSeconds)
			Refresh(context);
		PollRefresh(context);
		m_Visible = true;

		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		const ImVec2 available = ImGui::GetContentRegionAvail();
		const float footerHeight = std::round(ImGui::GetFrameHeight() * c_FooterHeightInFrames);
		const float sidebarWidth = std::min(std::round(fontSize * c_SidebarWidthInFontSizes), std::max(available.x * 0.5f, 1.0f));
		const float bodyHeight = std::max(available.y - footerHeight, 1.0f);

		const float sidebarPadding = std::round(fontSize * c_SidebarPaddingInFontSizes);
		if (BeginRegion("Sidebar", ImVec2(sidebarWidth, bodyHeight), colors.Chrome, ImVec2(sidebarPadding, sidebarPadding), ImGuiWindowFlags_NoScrollbar))
			DrawSidebar(context);
		ImGui::EndChild();
		// A hairline between the sidebar and the projects.
		const ImVec2 sidebarMax = ImGui::GetItemRectMax();
		ImGui::GetWindowDrawList()->AddLine(ImVec2(sidebarMax.x - 0.5f, ImGui::GetItemRectMin().y), ImVec2(sidebarMax.x - 0.5f, sidebarMax.y),
			ImGui::GetColorU32(colors.Border));

		ImGui::SameLine(0.0f, 0.0f);
		if (BeginRegion("Main", ImVec2(std::max(available.x - sidebarWidth, 1.0f), bodyHeight), colors.Panel, ImVec2(0.0f, 0.0f),
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
		{
			DrawMain(context);
		}
		ImGui::EndChild();

		if (BeginRegion("Footer", ImVec2(available.x, footerHeight), colors.Chrome, ImVec2(sidebarPadding, 0.0f), ImGuiWindowFlags_NoScrollbar))
			DrawFooter(context);
		ImGui::EndChild();
		const ImVec2 footerMin = ImGui::GetItemRectMin();
		ImGui::GetWindowDrawList()->AddLine(ImVec2(footerMin.x, footerMin.y + 0.5f), ImVec2(footerMin.x + available.x, footerMin.y + 0.5f),
			ImGui::GetColorU32(colors.Border));
	}

	void WelcomePanel::DrawSidebar(EditorPanelContext& context)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		EditorShell* shell = context.Shell;

		// The mark and the name.
		const float markSize = std::round(fontSize * c_MarkSizeInFontSizes);
		const ImVec2 markPosition = ImGui::GetCursorPos();
		UI::BrandMark(markSize);
		ImGui::SameLine(0.0f, style.ItemSpacing.x * 1.5f);
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Display);
		ImGui::SetCursorPosY(markPosition.y + (markSize - ImGui::GetTextLineHeight()) * 0.5f);
		ImGui::TextUnformatted(c_EngineName);
		ImGui::PopFont();
		ImGui::SetCursorPosY(markPosition.y + markSize + style.ItemSpacing.y);
		WrappedText("Worlds built in layers, by people and AI agents together.", colors.TextSecondary);
		ImGui::Dummy(ImVec2(0.0f, fontSize * c_SectionGapInFontSizes));

		// What starts work.
		UI::ButtonStyle primary;
		primary.Primary = true;
		primary.Enabled = shell != nullptr;
		if (UI::ActionButton("Welcome.NewProject", Icons::Plus, "New Project", "Create a project from a template", primary, -1.0f))
			shell->ShowNewProjectDialog({});
		UI::ButtonStyle secondary;
		secondary.Enabled = shell != nullptr;
		if (UI::ActionButton("Welcome.OpenProject", Icons::FolderOpen, "Open Project...", "Open a project file (.stproj)", secondary, -1.0f))
			shell->ShowOpenProjectDialog();
		// A sample at once, or a choice when there are several.
		UI::ButtonStyle sample;
		sample.Enabled = shell != nullptr && !m_Samples.empty();
		if (UI::ActionButton("Welcome.OpenSample", Icons::Gamepad2, "Open Sample...", "Open a copy of a finished game made with Strata", sample, -1.0f))
		{
			if (m_Samples.size() == 1)
				shell->ShowOpenSampleDialog(m_Samples.front().Id);
			else
				ImGui::OpenPopup("Samples");
		}
		if (ImGui::BeginPopup("Samples"))
		{
			for (const Starter& entry : m_Samples)
			{
				if (ImGui::MenuItem(entry.Name.c_str()))
					shell->ShowOpenSampleDialog(entry.Id);
				UI::ItemProbe::Record("Welcome.SampleMenu." + entry.Id);
			}
			ImGui::EndPopup();
		}

		// Asked once, beside what starts work: the person's answer is a preference, kept for every project.
		const EditorPreferences& preferences = context.Context.GetPreferences();
		if (!EditorKeymapSettings::IsChosen(preferences) && preferences.GetReadOnlyReason().empty())
		{
			ImGui::Dummy(ImVec2(0.0f, fontSize * c_SectionGapInFontSizes));
			DrawKeymapQuestion(context);
		}
		else if (m_KeymapAnswer)
		{
			// What the answer did, where the question was, for the rest of the session.
			ImGui::Dummy(ImVec2(0.0f, fontSize * c_SectionGapInFontSizes));
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			WrappedText(*m_KeymapAnswer, UI::GetThemeColors().TextSecondary);
			ImGui::PopFont();
			UI::ItemProbe::Record("Welcome.Keymap.Answer", true, 0, *m_KeymapAnswer);
		}

		// The way past the launcher, at the bottom.
		const float bottom = ImGui::GetWindowHeight() - style.WindowPadding.y - ImGui::GetTextLineHeight();
		if (ImGui::GetCursorPosY() < bottom)
			ImGui::SetCursorPosY(bottom);
		if (UI::LinkButton("Welcome.ContinueWithoutProject", "Continue without a project", Icons::ArrowRight,
			"Edit an untitled scene with the built-in meshes and materials; saving needs a project") && shell)
		{
			shell->DismissLauncher();
		}
	}

	WelcomePanel::Grid WelcomePanel::GetGrid(float width, size_t recentCount, size_t starterCount)
	{
		const float gap = ImGui::GetStyle().ItemSpacing.x;
		const float minColumnWidth = ImGui::GetFontSize() * c_ColumnMinWidthInFontSizes;
		const size_t fitting = std::max<size_t>(1, static_cast<size_t>((width + gap) / (minColumnWidth + gap)));
		// As many columns as the longest row of cards needs, up to what fits: the recent projects fill their rows, and the
		// starters stretch over the same width, so the sections end at one right edge.
		Grid grid;
		grid.Columns = static_cast<int>(std::clamp<size_t>(std::max(recentCount, starterCount), 1, fitting));
		const float columns = static_cast<float>(grid.Columns);
		grid.ColumnWidth = std::max(std::floor((width - gap * (columns - 1.0f)) / columns), 1.0f);
		grid.Width = grid.ColumnWidth * columns + gap * (columns - 1.0f);
		return grid;
	}

	void WelcomePanel::DrawMain(EditorPanelContext& context)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		// One column of content, at most c_ContentMaxWidthInFontSizes wide and centered in the main area: the hero's greeting
		// and strata and every section below line up on its edges, also on wide displays.
		const float padding = std::round(fontSize * c_MainPaddingInFontSizes);
		const float mainWidth = ImGui::GetContentRegionAvail().x;
		const float contentWidth = std::max(std::min(mainWidth - padding * 2.0f, std::round(fontSize * c_ContentMaxWidthInFontSizes)), 1.0f);
		const float contentLeft = std::max(std::floor((mainWidth - contentWidth) * 0.5f), 0.0f);
		DrawHero(mainWidth, contentLeft, contentWidth);

		// Below the hero, the content scrolls when the window is short.
		if (BeginRegion("Content", ImVec2(0.0f, 0.0f), UI::WithAlpha(colors.Panel, 0.0f), ImVec2(contentLeft, padding)))
		{
			const float width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
			if (!m_Error.empty())
				DrawErrorBanner(width);

			// The heading and how many there are.
			UI::Heading("Recent projects", UI::TextSize::Title);
			if (!m_RecentProjects.empty())
			{
				ImGui::SameLine(0.0f, style.ItemSpacing.x * 1.5f);
				UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
				ImGui::SetCursorPosY(ImGui::GetCursorPosY() + style.FramePadding.y * 0.5f);
				ImGui::PushStyleColor(ImGuiCol_Text, colors.TextDisabled);
				ImGui::Text("%zu", m_RecentProjects.size());
				ImGui::PopStyleColor();
				ImGui::PopFont();
				// The search at the right end of the heading's line.
				const float searchWidth = std::round(fontSize * c_SearchWidthInFontSizes);
				ImGui::SameLine(std::max(ImGui::GetCursorStartPos().x + width - searchWidth, ImGui::GetCursorPosX()));
				UI::SearchField("Welcome.Search", m_Search, "Search projects", searchWidth, "Projects whose name or path contains every word");
			}
			ImGui::Spacing();
			// One grid for every section, so their cards line up; wide blocks (the note without recent projects, the agent
			// card) span all of its columns.
			const Grid grid = GetGrid(width, m_RecentProjects.size(), m_Templates.size() + m_Samples.size());
			if (m_RecentProjects.empty())
				DrawEmptyState(grid.Width);
			else
				DrawRecentProjects(context, grid);

			ImGui::Dummy(ImVec2(0.0f, fontSize * c_SectionGapInFontSizes));
			DrawStarters(context, grid);
			ImGui::Dummy(ImVec2(0.0f, fontSize * c_SectionGapInFontSizes));
			DrawAgentCard(context, grid.Width);
		}
		ImGui::EndChild();
	}

	void WelcomePanel::DrawHero(float width, float contentLeft, float contentWidth)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const UI::ThemePalette& palette = UI::GetThemePalette();
		const float fontSize = ImGui::GetFontSize();
		const float height = std::round(fontSize * c_HeroHeightInFontSizes);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 max(min.x + width, min.y + height);
		ImGui::Dummy(ImVec2(width, height));
		ImDrawList* drawList = ImGui::GetWindowDrawList();

		// A band of the chrome's color that fades into the page, and on its right the strata: the mark's bands, drawn
		// large and staggered, emerging from the page toward the content's right edge.
		const ImU32 chrome = ImGui::GetColorU32(colors.Chrome);
		const ImU32 page = ImGui::GetColorU32(colors.Panel);
		drawList->AddRectFilledMultiColor(min, max, chrome, chrome, page, page);
		drawList->PushClipRect(min, max, true);
		const ImVec4 bandColors[] = { palette.Sandstone, palette.Ochre, palette.Rust, palette.Umber };
		const float thickness = std::round(height * 0.12f);
		const float gap = std::round(height * 0.07f);
		const float length = std::clamp(contentWidth * 0.38f, height * 2.5f, height * 6.0f);
		const float stagger = height * 0.32f;
		const float top = min.y + std::round((height - (thickness * 4.0f + gap * 3.0f)) * 0.5f);
		const float contentRight = min.x + contentLeft + contentWidth;
		for (int index = 0; index < 4; index++)
		{
			const float right = contentRight - stagger * static_cast<float>(index);
			const float y = top + static_cast<float>(index) * (thickness + gap);
			const float radius = thickness * 0.5f;
			// Opaque, mixed with the chrome as if translucent: the rounded end overlaps the fade without a seam.
			const ImVec4& color = bandColors[index];
			const ImVec4 mixed(colors.Chrome.x + (color.x - colors.Chrome.x) * c_HeroBandAlpha, colors.Chrome.y + (color.y - colors.Chrome.y) * c_HeroBandAlpha,
				colors.Chrome.z + (color.z - colors.Chrome.z) * c_HeroBandAlpha, 1.0f);
			const ImU32 solid = ImGui::GetColorU32(mixed);
			const ImU32 clear = ImGui::GetColorU32(UI::WithAlpha(mixed, 0.0f));
			const float fadeEnd = right - thickness;
			drawList->AddRectFilledMultiColor(ImVec2(right - length, y), ImVec2(fadeEnd, y + thickness), clear, solid, solid, clear);
			drawList->AddRectFilled(ImVec2(fadeEnd - radius, y), ImVec2(right, y + thickness), solid, radius, ImDrawFlags_RoundCornersRight);
		}
		drawList->PopClipRect();
		drawList->AddLine(ImVec2(min.x, max.y - 0.5f), ImVec2(max.x, max.y - 0.5f), ImGui::GetColorU32(colors.Border));

		// The greeting, at the content's left edge.
		const float textLeft = min.x + contentLeft;
		const float textWidth = std::max(std::min(contentWidth * 0.5f, fontSize * c_HeroTextWidthInFontSizes), fontSize * 10.0f);
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Display);
		const float titleHeight = ImGui::GetTextLineHeight();
		ImGui::PopFont();
		const char* subtitle = "Create a project from a template, pick up where you left off, or let an AI agent build alongside you.";
		const float subtitleHeight = ImGui::CalcTextSize(subtitle, nullptr, false, textWidth).y;
		const float textTop = min.y + std::round((height - titleHeight - ImGui::GetStyle().ItemSpacing.y - subtitleHeight) * 0.5f);
		ImGui::SetCursorScreenPos(ImVec2(textLeft, textTop));
		UI::Heading("Welcome to Strata", UI::TextSize::Display);
		ImGui::SetCursorScreenPos(ImVec2(textLeft, ImGui::GetCursorScreenPos().y));
		WrappedText(subtitle, colors.TextSecondary, textWidth);
		ImGui::SetCursorScreenPos(ImVec2(min.x, max.y));
	}

	void WelcomePanel::DrawErrorBanner(float width)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, style.FrameRounding * 1.5f);
		if (BeginRegion("Error", ImVec2(width, 0.0f), UI::WithAlpha(colors.Error, 0.14f), ImVec2(style.FramePadding.x * 2.0f, style.FramePadding.y * 2.0f),
			ImGuiWindowFlags_NoScrollbar, ImGuiChildFlags_AutoResizeY))
		{
			const float closeSize = ImGui::GetFrameHeight();
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Error);
			ImGui::TextUnformatted(Icons::CircleAlert);
			ImGui::PopStyleColor();
			ImGui::SameLine();
			WrappedText(m_Error, colors.Text, std::max(ImGui::GetContentRegionAvail().x - closeSize - style.ItemSpacing.x, 1.0f));
			ImGui::SameLine(std::max(ImGui::GetWindowWidth() - style.WindowPadding.x - closeSize, 0.0f));
			if (UI::IconButton("Welcome.DismissError", Icons::X, "Dismiss"))
				m_Error.clear();
		}
		ImGui::EndChild();
		ImGui::PopStyleVar();
		ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize() * c_SectionGapInFontSizes * 0.5f));
	}

	void WelcomePanel::DrawRecentProjects(EditorPanelContext& context, const Grid& grid)
	{
		const float cardHeight = std::round(ImGui::GetFontSize() * c_RecentCardHeightInFontSizes);
		const int64_t now = GetUnixTime();

		// The cards the search leaves, in balanced rows of at most the grid's columns, as the starters' (GetCardsPerRow).
		std::vector<size_t> visible;
		for (size_t index = 0; index < m_RecentProjects.size(); index++)
		{
			if (m_Search.empty() || MatchesSearch(m_RecentProjects[index], m_Search))
				visible.push_back(index);
		}
		const float gap = ImGui::GetStyle().ItemSpacing.x;
		const size_t perRow = GetCardsPerRow(visible.size(), static_cast<size_t>(grid.Columns));

		// Actions run after the loop: they change the list it walks.
		std::filesystem::path open;
		std::filesystem::path remove;
		const size_t shown = visible.size();
		for (size_t position = 0; position < visible.size(); position++)
		{
			const size_t index = visible[position];
			const RecentProject& project = m_RecentProjects[index];
			if (position % perRow != 0)
				ImGui::SameLine();
			const ImVec2 cardSize(GetCardWidth(position, visible.size(), perRow, grid.Width, gap), cardHeight);
			const std::string id = fmt::format("Welcome.Recent.{}", index);
			const std::string initials = UI::GetInitials(project.Name);
			const std::string path = UI::DisplayPath(project.Path.parent_path());
			std::string detail = "Opened " + UI::DescribeTimeAgo(project.LastOpened, now);
			if (!project.EngineVersion.empty() && project.EngineVersion != c_EngineVersion)
				detail += " \xC2\xB7 Strata " + project.EngineVersion;
			UI::EntryCardContent content;
			content.Badge = initials;
			content.BadgeColor = GetBadgeColor(project.Name);
			content.Title = project.Name;
			content.Subtitle = path;
			content.Detail = detail;
			if (nvrhi::ITexture* picture = GetCardImage(project.Path))
			{
				content.Image = static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(picture));
				content.ImageAspect = static_cast<float>(picture->getDesc().width) / static_cast<float>(std::max(picture->getDesc().height, 1u));
			}
			if (UI::EntryCard(id.c_str(), content, cardSize))
				open = project.Path;
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_DelayNormal))
				ImGui::SetTooltip("%s", UI::DisplayPath(project.Path).c_str());
			if (ImGui::BeginPopupContextItem())
			{
				if (ImGui::MenuItem("Open"))
					open = project.Path;
				if (ImGui::MenuItem("Show in Folder") && !Platform::OpenWithDefaultApplication(FileSystem::ToUTF8(project.Path.parent_path())))
					ShowError(fmt::format("The folder of '{}' could not be shown", project.Name));
				if (ImGui::MenuItem("Copy Path"))
					ImGui::SetClipboardText(UI::DisplayPath(project.Path).c_str());
				ImGui::Separator();
				if (ImGui::MenuItem("Remove from List"))
					remove = project.Path;
				ImGui::EndPopup();
			}
		}
		if (shown == 0)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
			ImGui::TextUnformatted("No recent project matches the search");
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("Welcome.NoMatch");
		}
		if (!remove.empty())
			RemoveRecentProject(context, remove);
		if (!open.empty())
			OpenRecentProject(context, open);
	}

	void WelcomePanel::DrawStarters(EditorPanelContext& context, const Grid& grid)
	{
		// The templates (into the New Project dialog) and the samples (opened as copies), as cards in rows.
		struct StarterCard
		{
			std::string ProbeKey;
			const char* Icon;
			std::string Title;
			const Starter* Source;
			bool Sample;
		};
		std::vector<StarterCard> cards;
		for (const Starter& starter : m_Templates)
		{
			const char* icon = starter.Id == ProjectTemplates::c_Basic3D ? Icons::MountainSnow : (starter.Id == ProjectTemplates::c_Empty ? Icons::Box : Icons::LayoutTemplate);
			cards.push_back({ "Welcome.Template." + starter.Id, icon, starter.Name, &starter, false });
		}
		for (const Starter& sample : m_Samples)
			cards.push_back({ "Welcome.Sample." + sample.Id, Icons::Gamepad2, sample.Name + " sample", &sample, true });
		if (cards.empty())
			return;

		UI::Heading("Start something new", UI::TextSize::Title);
		ImGui::Spacing();
		// Balanced rows of at most the grid's columns, each stretched over the grid's width; one height for all.
		const float gap = ImGui::GetStyle().ItemSpacing.x;
		const size_t perRow = GetCardsPerRow(cards.size(), static_cast<size_t>(grid.Columns));
		const auto getCardWidth = [&](size_t index) { return GetCardWidth(index, cards.size(), perRow, grid.Width, gap); };
		// A sample with a picture shows it (the icon while it loads): its card keeps the picture's place from the start.
		std::vector<std::optional<UI::CardPicture>> pictures(cards.size());
		for (size_t index = 0; index < cards.size(); index++)
		{
			if (cards[index].Sample && !cards[index].Source->Picture.empty())
			{
				UI::CardPicture picture;
				if (nvrhi::ITexture* texture = GetSampleImage(cards[index].Source->Picture))
				{
					picture.Texture = static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture));
					picture.Aspect = static_cast<float>(texture->getDesc().width) / static_cast<float>(std::max(texture->getDesc().height, 1u));
				}
				pictures[index] = picture;
			}
		}
		float height = 0.0f;
		for (size_t index = 0; index < cards.size(); index++)
		{
			height = std::max(height, UI::GetCardHeight(getCardWidth(index), true, cards[index].Title, cards[index].Source->Description,
				pictures[index] ? &*pictures[index] : nullptr));
		}
		for (size_t index = 0; index < cards.size(); index++)
		{
			const StarterCard& card = cards[index];
			if (index % perRow != 0)
				ImGui::SameLine();
			const ImVec2 size(getCardWidth(index), height);
			if (UI::Card(card.ProbeKey.c_str(), card.Icon, card.Title, card.Source->Description, size, false, pictures[index] ? &*pictures[index] : nullptr)
				&& context.Shell)
			{
				if (card.Sample)
					context.Shell->ShowOpenSampleDialog(card.Source->Id);
				else
					context.Shell->ShowNewProjectDialog(card.Source->Id);
			}
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_DelayNormal))
				ImGui::SetTooltip("%s", card.Sample ? "Open a copy of this finished game in a folder you choose" : "Create a project from this template");
		}
	}

	void WelcomePanel::DrawEmptyState(float width)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		// A quiet well where the cards will be: what goes there and how to start.
		const float height = std::round(fontSize * c_RecentCardHeightInFontSizes * 1.6f);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 max(min.x + width, min.y + height);
		ImGui::Dummy(ImVec2(width, height));
		UI::ItemProbe::Record("Welcome.EmptyState");
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float rounding = style.FrameRounding * 2.0f;
		drawList->AddRectFilled(min, max, ImGui::GetColorU32(UI::WithAlpha(colors.Chrome, 0.5f)), rounding);
		drawList->AddRect(min, max, ImGui::GetColorU32(colors.Border), rounding);

		const float markSize = std::round(fontSize * c_MarkSizeInFontSizes);
		const float textWidth = std::min(fontSize * c_EmptyStateWidthInFontSizes, width - markSize - fontSize * 4.0f);
		const char* note = "Projects you create or open show up here. Start from a template with New Project, or open the Tetris sample to see a "
			"finished game made by an AI agent.";
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Title);
		const float titleHeight = ImGui::GetTextLineHeight();
		ImGui::PopFont();
		const float noteHeight = ImGui::CalcTextSize(note, nullptr, false, std::max(textWidth, 1.0f)).y;
		const float contentLeft = min.x + fontSize * 1.5f;
		ImGui::SetCursorScreenPos(ImVec2(contentLeft, min.y + (height - markSize) * 0.5f));
		UI::BrandMark(markSize, false);
		const float textLeft = contentLeft + markSize + fontSize * 1.5f;
		ImGui::SetCursorScreenPos(ImVec2(textLeft, min.y + std::round((height - titleHeight - style.ItemSpacing.y - noteHeight) * 0.5f)));
		UI::Heading("No recent projects yet", UI::TextSize::Title);
		ImGui::SetCursorScreenPos(ImVec2(textLeft, ImGui::GetCursorScreenPos().y));
		WrappedText(note, colors.TextSecondary, std::max(textWidth, 1.0f));
		ImGui::SetCursorScreenPos(ImVec2(min.x, max.y + style.ItemSpacing.y));
	}

	void WelcomePanel::DrawKeymapQuestion(EditorPanelContext& context)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
		WrappedText("Which editor are your hands used to?", colors.Text);
		ImGui::PopFont();
		UI::ItemProbe::Record("Welcome.Keymap");
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		WrappedText("Strata's keys and mouse buttons follow it. File > Preferences > Keymap changes it later.", colors.TextSecondary);
		ImGui::PopFont();
		// Unity's and Godot's hands know Strata's own keys (Alt+left orbits, W, E and R pick the gizmos).
		struct Answer
		{
			const char* Id;
			const char* Label;
			const char* Preset;
			const char* Tooltip;
		};
		const Answer answers[] = {
			{ "Welcome.Keymap.Blender", "Blender", EditorKeymap::c_BlenderPreset, "Blender's keys: middle drag orbits, G, R and S transform, X deletes" },
			{ "Welcome.Keymap.Unity", "Unity", EditorKeymap::c_StrataPreset, "Strata's keys, close to Unity's: Alt+left drag orbits, W, E and R pick the gizmos" },
			{ "Welcome.Keymap.Godot", "Godot", EditorKeymap::c_StrataPreset, "Strata's keys, close to Godot's: W, E and R pick the gizmos" } };
		for (const Answer& answer : answers)
		{
			if (UI::ActionButton(answer.Id, Icons::Keyboard, answer.Label, answer.Tooltip, {}, -1.0f))
			{
				const nlohmann::json set = RunEditorCommand(context.Context, context.Commands, "preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
					{ "value", EditorKeymapSettings::WithField(context.Context.GetPreferences(), EditorKeymapSettings::c_PresetField, answer.Preset) } });
				if (!set.is_null())
				{
					const bool blender = std::string_view(answer.Preset) == EditorKeymap::c_BlenderPreset;
					m_KeymapAnswer = blender
						? "Blender keys are on: a middle drag orbits, G, R and S move, turn and scale, and X, Y and Z during them are Blender's axes "
						  "(Z up), while the Inspector and the gizmo show Strata's (Y up). File > Preferences > Keymap changes them."
						: "Strata's keys are on: Alt+left drag orbits, W, E and R pick the gizmos. File > Preferences > Keymap changes them.";
				}
			}
		}
	}

	void WelcomePanel::DrawAgentCard(EditorPanelContext& context, float width)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const EditorEnvironment environment = context.Shell ? context.Shell->GetEnvironment() : EditorEnvironment();
		const EditorAutomationState automation = context.Shell ? context.Shell->GetAutomationState() : EditorAutomationState();

		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, style.FrameRounding * 2.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.WindowPadding.x * 2.0f, style.WindowPadding.y * 2.0f));
		ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.Raised);
		const bool visible = ImGui::BeginChild("Agent", ImVec2(width, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
			ImGuiWindowFlags_NoScrollbar);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(2);
		if (visible)
		{
			// The title, and on its right whether an agent can connect or is connected.
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Title);
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Accent);
			ImGui::TextUnformatted(Icons::Bot);
			ImGui::PopStyleColor();
			ImGui::PopFont();
			ImGui::SameLine();
			UI::Heading("Connect an AI agent", UI::TextSize::Title);

			std::string state;
			std::string tooltip = "The editor's automation server: agents find it through its session file (StrataCLI)";
			ImVec4 stateColor = colors.TextSecondary;
			const char* stateIcon = Icons::Radio;
			if (!automation.Running && automation.Enabled)
			{
				// Asked for, but it could not start (a taken --automation-port, a session file that cannot be written).
				state = "Automation failed";
				tooltip = "Automation could not start, so agents cannot reach this editor: " + automation.Error;
				stateColor = colors.Error;
				stateIcon = Icons::CircleAlert;
			}
			else if (!automation.Running)
			{
				state = "Automation is off";
				tooltip = "Started with --no-automation: agents cannot reach this editor";
				stateColor = colors.Warning;
				stateIcon = Icons::CircleAlert;
			}
			else if (automation.Clients > 0)
			{
				state = fmt::format("{} {} connected", automation.Clients, automation.Clients == 1 ? "agent" : "agents");
				stateColor = colors.Success;
				stateIcon = Icons::PlugZap;
			}
			else
			{
				state = fmt::format("Ready on port {}", automation.Port);
			}
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			const float pillWidth = style.FramePadding.x * 2.0f + ImGui::CalcTextSize(stateIcon).x + style.ItemInnerSpacing.x + ImGui::CalcTextSize(state.c_str()).x;
			ImGui::SameLine(std::max(ImGui::GetWindowWidth() - style.WindowPadding.x - pillWidth, ImGui::GetCursorPosX()));
			UI::Pill("Welcome.AgentStatus", stateIcon, state, stateColor, tooltip.c_str());
			ImGui::PopFont();

			WrappedText("Claude Code and other MCP clients work in this editor with the same commands as its menus: they create projects, "
				"build scenes and scripts, play, test and export. Add Strata to Claude Code once:", colors.TextSecondary);
			ImGui::Spacing();
			if (!environment.CLIExecutable.empty())
				UI::CopyableCode("Welcome.AgentCommand", GetAgentCommandLine(environment.CLIExecutable));
			else
				WrappedText("StrataCLI is not next to this editor: build the StrataCLI target to connect agents.", colors.Warning);
		}
		ImGui::EndChild();
		UI::ItemProbe::Record("Welcome.AgentCard");
	}

	void WelcomePanel::DrawFooter(EditorPanelContext& context)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const EditorEnvironment environment = context.Shell ? context.Shell->GetEnvironment() : EditorEnvironment();

		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		const float height = ImGui::GetWindowHeight();
		const float markSize = std::round(ImGui::GetFontSize());
		ImGui::SetCursorPosY((height - markSize) * 0.5f);
		UI::BrandMark(markSize, false);
		ImGui::SameLine();

		std::string text = fmt::format("{} {} \xC2\xB7 {}", c_EngineName, c_EngineVersion, c_EngineCommit);
		if (environment.GraphicsDevice)
			text += fmt::format(" \xC2\xB7 {} \xC2\xB7 {} {}", environment.GraphicsDevice->AdapterName, environment.GraphicsDevice->API, environment.GraphicsDevice->APIVersion);
		else
			text += " \xC2\xB7 no GPU";
		if (environment.StartupSeconds)
			text += fmt::format(" \xC2\xB7 started in {:.2f} s", *environment.StartupSeconds);
		ImGui::SetCursorPosY((height - ImGui::GetTextLineHeight()) * 0.5f);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextDisabled);
		ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
		ImGui::PopStyleColor();

		const char* about = "About Strata";
		const float aboutWidth = ImGui::CalcTextSize(about).x;
		ImGui::SameLine(std::max(ImGui::GetWindowWidth() - style.WindowPadding.x - aboutWidth, ImGui::GetCursorPosX() + style.ItemSpacing.x));
		ImGui::SetCursorPosY((height - ImGui::GetTextLineHeight()) * 0.5f);
		if (UI::LinkButton("Welcome.About", about, nullptr, "Version, GPU, startup time and third-party notices") && context.Shell)
			context.Shell->ShowAboutDialog();
		ImGui::PopFont();
	}

	void WelcomePanel::OpenRecentProject(EditorPanelContext& context, const std::filesystem::path& projectFile)
	{
		// The action may run in a later frame (after the question about unsaved changes): it keeps what outlives the frame.
		EditorContext* editor = &context.Context;
		const EditorCommandRegistry* commands = &context.Commands;
		EditorCommandRunner* runner = &context.Runner;
		// With a shell, the person has answered the question about unsaved changes by the time the project opens; without one,
		// unsaved changes make the command fail.
		auto open = [this, editor, commands, runner, projectFile](bool force)
		{
			// The project opens at once; its start scene loads over the next frames, through the runner.
			const std::string error = StartEditorCommand(*runner, *editor, *commands, "project.open",
				{ { "path", FileSystem::ToUTF8(projectFile) }, { "force", force } });
			if (!error.empty())
				ShowError(fmt::format("Could not open {}: {}", UI::DisplayPath(projectFile), error));
		};
		if (context.Shell)
			context.Shell->RequestDiscardChanges([open]() { open(true); });
		else
			open(false);
		m_RefreshedAt = 0.0;
	}

	void WelcomePanel::RemoveRecentProject(EditorPanelContext& context, const std::filesystem::path& projectFile)
	{
		const EditorCommandResult result = context.Commands.Execute(context.Context, "editor.removeRecentProject", { { "path", FileSystem::ToUTF8(projectFile) } }, CommandOrigin { CommandSource::UI });
		if (!result.Success)
			ShowError(result.Error);
		UpdateRecentProjects(context.Context.GetRecentProjects());
	}

}
