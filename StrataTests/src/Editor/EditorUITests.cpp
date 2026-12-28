#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Audio/AudioTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/UIRectEdit.h"
#include "Editor/EditorFrameRate.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorPreferences.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Panels/ConsolePanel.h"
#include "Panels/GameViewPanel.h"
#include "Panels/StreamingPanel.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportToolbar.h"
#include "Scripting/ScriptTestUtils.h"
#include "TestHelpers.h"
#include "UI/EditorFonts.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/FrameProfiler.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Events/ApplicationEvent.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/GameUI/GameUIScene.h>
#include <Strata/Input/GamepadCodes.h>
#include <Strata/Input/Input.h>
#include <Strata/Network/EditorSession.h>
#include <Strata/Network/RpcClient.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/AccelerationStructures.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scripting/ScriptEngine.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Editor.FrameRate's defaults, in its stored form.
	const nlohmann::json c_DefaultFrameRatePreferences = { { "IdleAfterSeconds", 0.5 }, { "IdleFrameRate", "30" }, { "UnfocusedIdleFrameRate", "10" },
		{ "ActiveFrameRate", "Unlimited" } };

	// preferences.set of Editor.FrameRate: the defaults with `values` over them (the command replaces the whole section).
	void SetFrameRatePreferences(HarnessEditor& editor, const nlohmann::json& values)
	{
		nlohmann::json value = c_DefaultFrameRatePreferences;
		value.update(values);
		editor.Run("preferences.set", { { "section", EditorFrameRate::c_SettingsSection }, { "value", value } });
	}

}

namespace
{

	ImU32 ToColor(const ImVec4& color)
	{
		return UI::ToColorU32(color);
	}

	// Script builds that run the test executable as CMake (STRATA_TEST_FAKE_CMAKE=succeed): they build nothing.
	ScriptBuildSettings MakeFakeScriptBuild()
	{
		ScriptBuildSettings settings = ScriptBuildSettings::GetEngineDefaults();
		settings.CMake = GetTestExecutablePath();
		return settings;
	}

	// Whether the last frame drew a filled shape of exactly this color inside the rectangle (ImGui's draw data).
	bool DrewColor(const ImVec2& min, const ImVec2& max, ImU32 color)
	{
		const ImDrawData* drawData = ImGui::GetDrawData();
		if (!drawData)
			return false;
		for (const ImDrawList* list : drawData->CmdLists)
		{
			for (const ImDrawVert& vertex : list->VtxBuffer)
			{
				if (vertex.col == color && vertex.pos.x >= min.x && vertex.pos.x <= max.x && vertex.pos.y >= min.y && vertex.pos.y <= max.y)
					return true;
			}
		}
		return false;
	}

	float GetWindowFraction(ImGuiWindow* window, const ImVec2& display, bool width)
	{
		REQUIRE(window);
		return width ? window->Size.x / display.x : window->Size.y / display.y;
	}

	// The status bar's pills, left to right, when every stream of work has one.
	const std::vector<std::string> c_EveryStatusPill = { "Status.PlayState", "Status.Frame", "Status.Assets", "Status.Automation", "Status.Scripts",
		"Status.InputHolds", "Status.Errors" };

	// Makes every pill of the status bar show in an editor started with automation (sessions in `sessions`): two agents (the
	// automation pill names the first), a loaded module (its name and classes), a game playing with keys a tool holds, and
	// errors (the feature scripts log some on purpose).
	void ShowEveryStatusPill(HarnessEditor& editor, const std::filesystem::path& sessions, RpcClient& first, RpcClient& second)
	{
		REQUIRE(editor.Context().HasProject());
		const std::vector<EditorSessionInfo> found = EditorSession::FindSessions(sessions);
		REQUIRE(found.size() == 1);
		REQUIRE_MESSAGE(first.Connect(found[0].Address, found[0].Port, found[0].Token, std::chrono::milliseconds(5000), "Claude Code"), first.GetLastError());
		REQUIRE_MESSAGE(second.Connect(found[0].Address, found[0].Port, found[0].Token, std::chrono::milliseconds(5000), "Visual Studio Code"),
			second.GetLastError());
		REQUIRE(editor.FramesUntil([&editor]() { return editor.GetPillText("Status.Automation").starts_with("2 agents"); }));
		editor.Run("script.load", { { "path", FileSystem::ToUTF8(GetFeatureScriptModule()) } });
		editor.RunToCompletion("play.start");
		editor.RunToCompletion("input.key", { { "key", "W" }, { "action", "press" }, { "wait", false } });
		editor.RunToCompletion("input.key", { { "key", "LeftShift" }, { "action", "press" }, { "wait", false } });
		editor.RunToCompletion("input.mouseButton", { { "button", "Left" }, { "action", "press" }, { "wait", false } });
		editor.Layer->GetPanels().SetOpen(EditorPanels::c_Console, false);
		ST_ERROR("EditorUITests: an error for the status bar");
		// The pills choose their texts by the width of the previous frame's.
		editor.Frames(3);
	}

	// Checks that the pills show side by side, left to right, and returns where the last one ends.
	float CheckPillsSideBySide(const std::vector<std::string>& pills)
	{
		float right = 0.0f;
		for (const std::string& pill : pills)
		{
			CAPTURE(pill);
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(pill);
			REQUIRE(item.has_value());
			MESSAGE(pill << ": '" << item->Text << "' from " << item->Min.x << " to " << item->Max.x);
			CHECK(item->Min.x >= right);
			right = item->Max.x;
		}
		return right;
	}

	// imgui.ini text as an editor without the given panels saved it: no windows and no open states of them, and the layout
	// version it wrote.
	std::string WithoutPanels(const std::string& settings, const std::vector<std::string>& panels, int layoutVersion)
	{
		std::string result;
		std::string section;
		bool skipping = false;
		size_t start = 0;
		while (start < settings.size())
		{
			const size_t end = settings.find('\n', start);
			const std::string line = settings.substr(start, end == std::string::npos ? std::string::npos : end - start);
			start = end == std::string::npos ? settings.size() : end + 1;
			if (line.starts_with("["))
			{
				section = line;
				skipping = std::any_of(panels.begin(), panels.end(), [&line](const std::string& panel) { return line == "[Window][" + panel + "]"; });
			}
			if (skipping)
				continue;
			if (section == "[StrataPanels][Open]"
				&& std::any_of(panels.begin(), panels.end(), [&line](const std::string& panel) { return line.starts_with(panel + "="); }))
			{
				continue;
			}
			if (section == "[StrataPanels][Layout]" && line.starts_with("Version="))
			{
				result += "Version=" + std::to_string(layoutVersion) + "\n";
				continue;
			}
			result += line + "\n";
		}
		return result;
	}

	// A panel for registry tests.
	class TestPanel : public EditorPanel
	{
	public:
		void OnImGuiRender(EditorPanelContext&) override { Draws++; }
		void OnHidden(EditorPanelContext&) override { Hides++; }

		int Draws = 0;
		int Hides = 0;
	};

	EditorPanelDescriptor MakeTestPanel(std::string id, std::string title = "Test Panel")
	{
		EditorPanelDescriptor descriptor;
		descriptor.Id = std::move(id);
		descriptor.Title = std::move(title);
		descriptor.Icon = Icons::Box;
		descriptor.Create = []() { return CreateScope<TestPanel>(); };
		return descriptor;
	}

}

TEST_SUITE("Editor.UI")
{
	TEST_CASE("The editor's fonts: Inter by default, SemiBold and Mono, with every icon")
	{
		ImGuiHarness harness;
		REQUIRE(harness.AreFontsLoaded());
		const ImGuiIO& io = ImGui::GetIO();
		ImFont* regular = UI::EditorFonts::Get(UI::EditorFont::Regular);
		ImFont* semiBold = UI::EditorFonts::Get(UI::EditorFont::SemiBold);
		ImFont* mono = UI::EditorFonts::Get(UI::EditorFont::Mono);
		REQUIRE(regular);
		REQUIRE(semiBold);
		REQUIRE(mono);
		CHECK(io.FontDefault == regular);
		CHECK(std::string_view(regular->GetDebugName()) == "Inter Regular");
		CHECK(std::string_view(semiBold->GetDebugName()) == "Inter SemiBold");
		CHECK(std::string_view(mono->GetDebugName()) == "JetBrains Mono");
		// Exactly the editor's fonts: ImGui's built-in one (AddFontDefault) is never added.
		REQUIRE(io.Fonts->Fonts.Size == 3);
		for (const ImFont* font : io.Fonts->Fonts)
			CHECK(std::string_view(font->GetDebugName()).find("Proggy") == std::string_view::npos);

		harness.Frame([&]()
		{
			// A frame draws with Inter at the body size.
			CHECK(ImGui::GetFont() == regular);
			CHECK(ImGui::GetFontSize() == doctest::Approx(UI::GetTextSize(UI::TextSize::Body)));
			UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Display);
			CHECK(ImGui::GetFont() == mono);
			CHECK(ImGui::GetFontSize() == doctest::Approx(UI::GetTextSize(UI::TextSize::Display)));
			ImGui::PopFont();

			// Every icon of UI/Icons.h has a glyph in the UI fonts (the icon font is merged into them), also in the text
			// fonts' own sizes.
			ImFontBaked* body = regular->GetFontBaked(UI::GetTextSize(UI::TextSize::Body));
			ImFontBaked* header = semiBold->GetFontBaked(UI::GetTextSize(UI::TextSize::Title));
			int missing = 0;
			for (const Icons::IconGlyph& icon : Icons::c_All)
			{
				if (!body->FindGlyphNoFallback(static_cast<ImWchar>(icon.Codepoint)) || !header->FindGlyphNoFallback(static_cast<ImWchar>(icon.Codepoint)))
				{
					if (missing++ < 5)
						FAIL_CHECK("No glyph for the icon " << icon.Name);
				}
			}
			CHECK(missing == 0);
			CHECK(Icons::c_All.size() > 1000);
			// Text glyphs come from Inter, not from the icon font.
			CHECK(body->FindGlyphNoFallback('A'));
			CHECK_FALSE(mono->GetFontBaked(UI::GetTextSize(UI::TextSize::Body))->FindGlyphNoFallback(static_cast<ImWchar>(Icons::c_FirstCodepoint)));
		});
		CHECK(harness.GetTextureRequestCount() > 0);
	}

	TEST_CASE("The editor draws its UI headless with the feature project, without id conflicts")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIFeature"));
		REQUIRE(editor.Context().HasProject());
		editor.Frames(3);
		CHECK(editor.Harness.GetHoveredItemIdCount() <= 1);

		// The panels are up, the toolbar and the status bar too.
		for (const char* panel : { EditorPanels::c_Viewport, EditorPanels::c_Hierarchy, EditorPanels::c_Inspector, EditorPanels::c_ContentBrowser,
			EditorPanels::c_Console })
		{
			CAPTURE(panel);
			ImGuiWindow* window = editor.FindPanelWindow(panel);
			REQUIRE(window);
			CHECK(window->Active);
		}
		for (const char* item : { "Toolbar.Play", "Toolbar.Move", "Toolbar.BuildScripts", "Status.PlayState", "Status.Assets", "Viewport.Grid" })
		{
			CAPTURE(item);
			CHECK(UI::ItemProbe::Find(item).has_value());
		}

		// With an entity selected the inspector shows its components; then the mouse goes over the whole window, so every
		// item that reacts to the mouse is hovered once: none shares its id with another (ConfigDebugHighlightIdConflicts).
		const nlohmann::json found = editor.Run("entity.find", { { "name", "Ball" } })["entities"];
		REQUIRE(found.size() == 1);
		editor.Run("selection.set", { { "entities", found } });
		editor.Frames(2);
		const float step = ImGui::GetFrameHeight() * 0.5f;
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		int conflicts = 0;
		for (float y = step * 0.5f; y < display.y && conflicts == 0; y += step)
		{
			for (float x = step * 0.5f; x < display.x && conflicts == 0; x += step * 2.0f)
			{
				editor.Harness.MoveMouse(ImVec2(x, y));
				editor.Frames(1);
				if (editor.Harness.GetHoveredItemIdCount() > 1)
				{
					conflicts++;
					FAIL_CHECK("Items with the same id (" << editor.Harness.GetPreviouslyHoveredId() << ") near " << x << ", " << y);
				}
			}
		}
		CHECK(conflicts == 0);
	}

	TEST_CASE("Clicking Play on the toolbar runs play.start, and Stop play.stop")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor({}, WithFeatureProject("EditorUIPlay"));
		editor.Frames(2);
		REQUIRE_FALSE(editor.Context().IsPlaying());
		// Stop is disabled while editing: the harness refuses to click it.
		CHECK_FALSE(editor.Click("Toolbar.Stop"));

		REQUIRE(editor.Click("Toolbar.Play"));
		CHECK(editor.Context().GetSceneState() == SceneState::Play);
		CHECK(editor.Context().GetActiveScene() != editor.Context().GetEditScene());
		editor.Frames(1);
		// Play is shown active (disabled while playing); Pause becomes available.
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.Play")->Enabled);
		REQUIRE(editor.Click("Toolbar.Pause"));
		CHECK(editor.Context().IsPaused());
		REQUIRE(editor.Click("Toolbar.Stop"));
		CHECK_FALSE(editor.Context().IsPlaying());
	}

	TEST_CASE("A content scale event restyles the UI and scales its fonts")
	{
		HarnessEditor editor;
		editor.Frames(2);
		const ImGuiStyle before = ImGui::GetStyle();
		CHECK(before.FontScaleDpi == 1.0f);

		WindowContentScaleEvent event(2.0f);
		editor.Harness.DispatchEvent(event, *editor.Layer);
		// Others may react to it too.
		CHECK_FALSE(event.Handled);
		const ImGuiStyle& after = ImGui::GetStyle();
		CHECK(after.FontScaleDpi == 2.0f);
		CHECK(after.FramePadding.x == before.FramePadding.x * 2.0f);
		CHECK(after.FramePadding.y == before.FramePadding.y * 2.0f);
		CHECK(after.ItemSpacing.x == before.ItemSpacing.x * 2.0f);
		CHECK(after.ItemSpacing.y == before.ItemSpacing.y * 2.0f);
		CHECK(after.IndentSpacing == before.IndentSpacing * 2.0f);
		CHECK(after.ScrollbarSize == before.ScrollbarSize * 2.0f);
		// Still the theme, not ImGui's style.
		CHECK(after.Colors[ImGuiCol_CheckMark].x == UI::GetThemeColors().Accent.x);

		editor.Frames(1, ImGuiHarness::c_DeltaTime);
		editor.Harness.Frame([]()
		{
			CHECK(ImGui::GetFontSize() == doctest::Approx(UI::GetTextSize(UI::TextSize::Body) * 2.0f));
		});
	}

	TEST_CASE("editor.quit closes the editor through its host")
	{
		HarnessEditor editor;
		editor.Frames(1);
		CHECK(editor.Host->Running);
		editor.Run("editor.quit");
		editor.Frames(1);
		CHECK_FALSE(editor.Host->Running);
		CHECK(editor.Host->ExitCode == 0);
	}

	TEST_CASE("At 1600 x 900 the Hierarchy is wide enough for its names, also at 200%")
	{
		const ImVec2 display(1600.0f, 900.0f);
		for (const float scale : { 1.0f, 2.0f })
		{
			CAPTURE(scale);
			HarnessEditor editor({ display, scale }, WithFeatureProject("EditorUIHierarchyWidth"));
			editor.Frames(3);
			ImGuiWindow* hierarchy = editor.FindPanelWindow(EditorPanels::c_Hierarchy);
			ImGuiWindow* inspector = editor.FindPanelWindow(EditorPanels::c_Inspector);
			ImGuiWindow* scene = editor.FindPanelWindow(EditorPanels::c_Viewport);
			REQUIRE(hierarchy);
			REQUIRE(inspector);
			REQUIRE(scene);
			float fontSize = 0.0f;
			float nameWidth = 0.0f;
			editor.Harness.Frame([&]()
			{
				fontSize = ImGui::GetFontSize();
				nameWidth = ImGui::CalcTextSize("Environment Light").x;
			});
			// A row holds its arrow, icon and visibility toggle (about six text heights with paddings) beside the name:
			// names of seventeen characters show whole. (The dock's splitters take a few pixels of each node.)
			const float splitter = 0.25f * fontSize;
			CHECK(hierarchy->Size.x >= 16.0f * fontSize - splitter);
			CHECK(hierarchy->Size.x - 6.0f * fontSize >= nameWidth);
			CHECK(inspector->Size.x >= std::min(18.0f * fontSize, 0.3f * display.x) - splitter);
			// At 100% the shares stay as they were; the Scene view keeps the most of the width at either scale.
			if (scale == 1.0f)
				CHECK(GetWindowFraction(hierarchy, display, true) == doctest::Approx(0.15).epsilon(0.05));
			CHECK(GetWindowFraction(scene, display, true) >= 0.39f);
		}
	}

	TEST_CASE("The default layout is viewport first, with the Content Browser showing")
	{
		// The editor's window on this project's reference machine: 3840 x 2054 at 150%.
		const ImVec2 display(3840.0f, 2054.0f);
		HarnessEditor editor({ display, 1.5f }, WithFeatureProject("EditorUILayout"));
		editor.Frames(3);

		const ViewportPanel* viewport = editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
		REQUIRE(viewport);
		const glm::vec2 image = viewport->GetImageArea().Size;
		const float share = image.x * image.y / (display.x * display.y);
		MESSAGE("Viewport image: " << image.x << " x " << image.y << " = " << share * 100.0f << "% of the window");
		CHECK(share >= 0.45f);

		// About 15% of the width for the Hierarchy, 20% for the Inspector, and the bottom area under the viewport.
		CHECK(GetWindowFraction(editor.FindPanelWindow(EditorPanels::c_Hierarchy), display, true) == doctest::Approx(0.15).epsilon(0.05));
		CHECK(GetWindowFraction(editor.FindPanelWindow(EditorPanels::c_Inspector), display, true) == doctest::Approx(0.20).epsilon(0.05));
		ImGuiWindow* viewportWindow = editor.FindPanelWindow(EditorPanels::c_Viewport);
		REQUIRE(viewportWindow);
		ImGuiWindow* contentBrowser = editor.FindPanelWindow(EditorPanels::c_ContentBrowser);
		ImGuiWindow* console = editor.FindPanelWindow(EditorPanels::c_Console);
		REQUIRE(contentBrowser);
		REQUIRE(console);
		CHECK(contentBrowser->DockNode == console->DockNode);
		CHECK(contentBrowser->Pos.y >= viewportWindow->Pos.y + viewportWindow->Size.y - 1.0f);
		CHECK(contentBrowser->Size.x == doctest::Approx(viewportWindow->Size.x).epsilon(0.01));
		// The Content Browser is the bottom area's visible tab on first run; the Problems panel waits behind it.
		CHECK_FALSE(contentBrowser->Hidden);
		CHECK(console->Hidden);
		ImGuiWindow* problems = editor.FindPanelWindow(EditorPanels::c_Problems);
		REQUIRE(problems);
		CHECK(problems->DockNode == console->DockNode);
		CHECK(problems->Hidden);

		// The Asset tab shares the Inspector's place, behind it until an asset is inspected.
		ImGuiWindow* inspector = editor.FindPanelWindow(EditorPanels::c_Inspector);
		ImGuiWindow* assetInspector = editor.FindPanelWindow(EditorPanels::c_AssetInspector);
		REQUIRE(inspector);
		REQUIRE(assetInspector);
		CHECK(assetInspector->DockNode == inspector->DockNode);
		CHECK_FALSE(inspector->Hidden);
		CHECK(assetInspector->Hidden);
		// The instruments are closed until asked for (their status pills open them), and then join the bottom area.
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		for (const char* instrument : { EditorPanels::c_Streaming, EditorPanels::c_Performance, EditorPanels::c_Activity })
		{
			CAPTURE(instrument);
			CHECK_FALSE(panels.IsOpen(instrument));
			panels.Focus(instrument);
			editor.Frames(2);
			ImGuiWindow* window = editor.FindPanelWindow(instrument);
			REQUIRE(window);
			CHECK(window->DockNode == console->DockNode);
			CHECK_FALSE(window->Hidden);
		}
		CHECK(viewport->GetImageArea().Size.x * viewport->GetImageArea().Size.y == doctest::Approx(image.x * image.y));
	}

	TEST_CASE("A layout saved before the Problems and Activity panels gives way to the default layout, which docks them with the Console")
	{
		// A laptop-sized window at 100%, where a floating panel would cover the viewport.
		const ImVec2 display(1600.0f, 900.0f);
		std::string settings;
		{
			HarnessEditor editor({ display, 1.0f }, WithFeatureProject("LayoutBeforeProblems"));
			editor.Frames(3);
			size_t size = 0;
			settings = ImGui::SaveIniSettingsToMemory(&size);
		}
		REQUIRE(settings.find("[Window][Problems]") != std::string::npos);
		// Wave 2's editors had neither panel and wrote layout version 3.
		const std::string older = WithoutPanels(settings, { EditorPanels::c_Problems, EditorPanels::c_Activity }, 3);
		REQUIRE(older.find("[Window][Problems]") == std::string::npos);
		REQUIRE(older.find("Problems=") == std::string::npos);
		REQUIRE(older.find("[StrataPanels][Layout]\nVersion=3\n") != std::string::npos);

		HarnessEditor editor({ display, 1.0f }, WithFeatureProject("LayoutBeforeProblemsReopened"), older);
		editor.Frames(3);
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		ImGuiWindow* console = editor.FindPanelWindow(EditorPanels::c_Console);
		ImGuiWindow* contentBrowser = editor.FindPanelWindow(EditorPanels::c_ContentBrowser);
		ImGuiWindow* problems = editor.FindPanelWindow(EditorPanels::c_Problems);
		REQUIRE(console);
		REQUIRE(contentBrowser);
		REQUIRE(problems);
		// Problems is open from the start, a tab of the bottom area behind the Content Browser, not a window over the viewport.
		CHECK(panels.IsOpen(EditorPanels::c_Problems));
		REQUIRE(console->DockNode);
		CHECK(problems->DockNode == console->DockNode);
		CHECK(problems->Hidden);
		CHECK_FALSE(contentBrowser->Hidden);
		// Activity is closed until asked for, and then joins them.
		CHECK_FALSE(panels.IsOpen(EditorPanels::c_Activity));
		panels.Focus(EditorPanels::c_Activity);
		editor.Frames(2);
		ImGuiWindow* activity = editor.FindPanelWindow(EditorPanels::c_Activity);
		REQUIRE(activity);
		CHECK(activity->DockNode == console->DockNode);
		CHECK_FALSE(activity->Hidden);
		// The editor saves the current version, so the default layout is built once.
		size_t size = 0;
		const std::string saved = ImGui::SaveIniSettingsToMemory(&size);
		CHECK(saved.find("[StrataPanels][Layout]\nVersion=" + std::to_string(EditorLayer::c_LayoutVersion)) != std::string::npos);
	}

	TEST_CASE("Panels close and reopen, and imgui.ini remembers which are open")
	{
		// Without a project, past the launcher (Continue without a project): the dock space and its panels.
		std::string settings;
		{
			HarnessEditor editor;
			editor.Layer->DismissLauncher();
			editor.Frames(2);
			EditorPanelRegistry& panels = editor.Layer->GetPanels();
			CHECK(panels.IsOpen(EditorPanels::c_Console));
			panels.SetOpen(EditorPanels::c_Console, false);
			editor.Frames(1);
			ImGuiWindow* console = editor.FindPanelWindow(EditorPanels::c_Console);
			REQUIRE(console);
			CHECK_FALSE(console->Active);

			size_t size = 0;
			settings = ImGui::SaveIniSettingsToMemory(&size);
			CHECK(settings.find("[StrataPanels][Open]") != std::string::npos);
			CHECK(settings.find("Console=0") != std::string::npos);
			CHECK(settings.find("Hierarchy=1") != std::string::npos);
			CHECK(settings.find("[StrataPanels][Layout]\nVersion=" + std::to_string(EditorLayer::c_LayoutVersion)) != std::string::npos);
		}
		{
			// A new session with those settings keeps the Console closed until it is focused (e.g. by the errors pill).
			HarnessEditor editor({}, {}, settings);
			editor.Layer->DismissLauncher();
			editor.Frames(2);
			EditorPanelRegistry& panels = editor.Layer->GetPanels();
			CHECK_FALSE(panels.IsOpen(EditorPanels::c_Console));
			CHECK(panels.IsOpen(EditorPanels::c_Viewport));
			panels.Focus(EditorPanels::c_Console);
			editor.Frames(2);
			CHECK(panels.IsOpen(EditorPanels::c_Console));
			ImGuiWindow* console = editor.FindPanelWindow(EditorPanels::c_Console);
			REQUIRE(console);
			CHECK(console->Active);
			CHECK_FALSE(console->Hidden);
		}
		{
			// Settings of an older default layout are replaced by the current default layout, with every panel open.
			std::string outdated = settings;
			const std::string version = "Version=" + std::to_string(EditorLayer::c_LayoutVersion);
			outdated.replace(outdated.find(version), version.size(), "Version=1");
			HarnessEditor editor({}, {}, outdated);
			editor.Layer->DismissLauncher();
			editor.Frames(2);
			CHECK(editor.Layer->GetPanels().IsOpen(EditorPanels::c_Console));
		}
	}

	TEST_CASE("The panel registry checks what registers and draws open panels in their windows")
	{
		ImGuiHarness harness;
		EditorPanelRegistry registry;
		std::string error;
		CHECK_FALSE(registry.Register(MakeTestPanel(""), &error));
		CHECK_FALSE(registry.Register(MakeTestPanel("Bad=Id"), &error));
		CHECK_FALSE(registry.Register(MakeTestPanel("Bad###Id"), &error));
		CHECK_FALSE(registry.Register(MakeTestPanel("Untitled", ""), &error));
		EditorPanelDescriptor noFactory = MakeTestPanel("NoFactory");
		noFactory.Create = nullptr;
		CHECK_FALSE(registry.Register(std::move(noFactory), &error));
		EditorPanelDescriptor emptyFactory = MakeTestPanel("EmptyFactory");
		emptyFactory.Create = []() { return Scope<EditorPanel>(); };
		CHECK_FALSE(registry.Register(std::move(emptyFactory), &error));
		CHECK(registry.GetCount() == 0);

		REQUIRE_MESSAGE(registry.Register(MakeTestPanel("Test"), &error), error);
		CHECK_FALSE(registry.Register(MakeTestPanel("Test"), &error));
		EditorPanelDescriptor closed = MakeTestPanel("Closed", "Closed Panel");
		closed.OpenByDefault = false;
		closed.MenuPath = "Debug";
		REQUIRE(registry.Register(std::move(closed), &error));
		CHECK(registry.GetCount() == 2);
		CHECK(registry.GetWindowName("Test") == std::string(Icons::Box) + "  Test Panel###Test");
		CHECK(registry.GetWindowName("Missing").empty());
		CHECK_FALSE(registry.IsOpen("Closed"));

		TestPanel* open = registry.Get<TestPanel>("Test");
		TestPanel* hidden = registry.Get<TestPanel>("Closed");
		REQUIRE(open);
		REQUIRE(hidden);
		EditorContext context(EditorContextSpecification { false, false });
		EditorCommandRegistry commands;
		EditorCommandRunner runner;
		EditorPanelContext panelContext { context, commands, runner };
		harness.Frame([&]() { registry.OnImGuiRender(panelContext); });
		CHECK(open->Draws == 1);
		CHECK(hidden->Draws == 0);
		CHECK(hidden->Hides == 1);
		registry.SetOpen("Closed", true);
		harness.Frame([&]() { registry.OnImGuiRender(panelContext); });
		CHECK(hidden->Draws == 1);
	}

	TEST_CASE("Idle throttling lowers the frame rate only while nothing happens")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor;
		REQUIRE(editor.Layer->IsThrottlingEnabled());
		// Startup counts as activity.
		editor.Frames(2);
		CHECK(editor.Host->MaxFrameRate == 0);
		CHECK_FALSE(editor.Layer->IsIdle());

		// Nothing for a second: the focused editor idles at 30 frames per second, an unfocused one at 10.
		editor.Frames(1, 1.0f);
		CHECK(editor.Layer->IsIdle());
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		editor.Host->WindowFocused = false;
		editor.Frames(1);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultUnfocusedIdleFrameRate);
		editor.Host->WindowFocused = true;

		// Input: the full rate at once, and for half a second after it.
		editor.Harness.MoveMouse(ImVec2(400.0f, 300.0f));
		editor.Frames(1);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Frames(1, 0.3f);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Frames(1, 0.3f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		// A held key keeps it up even with the mouse at rest (e.g. flying the camera).
		editor.Harness.SetKey(ImGuiKey_W, true);
		editor.Frames(1);
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Harness.SetKey(ImGuiKey_W, false);
		editor.Frames(1);
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);

		// A running scene needs every frame; a paused one does not, unless it steps.
		editor.Run("play.start");
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Run("play.pause", { { "paused", true } });
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		// play.step answers once its steps ran (Run would wait for that): the runner keeps it pending while the frames step.
		bool stepped = false;
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "play.step", { { "frames", 5 } },
			[&stepped](const EditorCommandResult& result) { stepped = result.Success; });
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		REQUIRE(editor.FramesUntil([&stepped]() { return stepped; }));
		editor.Run("play.stop");
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);

		// Commands that take frames run at the full rate.
		bool waited = false;
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "editor.wait", { { "frames", 3 } },
			[&waited](const EditorCommandResult& result) { waited = result.Success; });
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Frames(4, 1.0f);
		CHECK(waited);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);

		// editor.status reports it.
		const nlohmann::json status = editor.Run("editor.status", { { "sections", { "editor" } } });
		const nlohmann::json& frameRate = status["editor"]["frameRate"];
		CHECK(frameRate["idle"] == true);
		CHECK(frameRate["cap"] == EditorFrameRate::c_DefaultIdleFrameRate);
		CHECK(frameRate["throttling"] == true);
		CHECK(frameRate["average"].get<double>() > 0.0);
		CHECK(status["editor"]["uiScale"] == 1.0);
		// The fake host has no window.
		CHECK(status["editor"]["window"].is_null());
	}

	TEST_CASE("The play toolbar shows game time, the fixed step and its rate while playing or paused, and nothing while editing")
	{
		HarnessEditor editor;
		editor.Frames(1);
		const std::filesystem::path directory = CreateTemporaryDirectory("PlayClock") / "Clock";
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Clock" }, { "template", "basic3d" } });
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Toolbar.Play").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.PlayClock").has_value());

		editor.Run("play.start");
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Toolbar.PlayClock").has_value());
		editor.Run("play.pause", { { "paused", true } });
		editor.Frames(2);
		const Ref<Scene> scene = editor.Context().GetActiveScene();
		REQUIRE(scene);
		const uint64_t before = editor.Context().GetFixedStepCount();
		bool stepped = false;
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "play.step", { { "frames", 3 } },
			[&stepped](const EditorCommandResult& result) { stepped = result.Success; });
		REQUIRE(editor.FramesUntil([&stepped]() { return stepped; }));
		editor.Frames(2);
		REQUIRE(editor.Context().GetFixedStepCount() == before + 3);
		// The time of the steps run since Play (not the scene's own clock, which starts again in each scene a game loads).
		REQUIRE(scene->GetFixedTimestep() == doctest::Approx(1.0f / 60.0f));
		const uint64_t steps = before + 3;
		const double seconds = static_cast<double>(steps) * static_cast<double>(scene->GetFixedTimestep());
		const std::optional<UI::ItemProbe::Item> clock = UI::ItemProbe::Find("Toolbar.PlayClock");
		REQUIRE(clock);
		CHECK(clock->Text == fmt::format("{:.2f} s \xC2\xB7 step {} \xC2\xB7 60 Hz", seconds, steps));
		// Paused, it holds still.
		editor.Frames(3);
		CHECK(UI::ItemProbe::Find("Toolbar.PlayClock")->Text == clock->Text);

		editor.Run("play.stop");
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.PlayClock").has_value());
	}

	TEST_CASE("The play clock reads seconds, then minutes from a minute on, and the fixed rate per second")
	{
		std::array<char, 96> text {};
		const auto format = [&text](uint64_t steps, float timestep)
		{
			return std::string(text.data(), EditorLayer::FormatPlayClock(text.data(), text.size(), steps, timestep));
		};
		CHECK(format(0, 1.0f / 60.0f) == "0.00 s \xC2\xB7 step 0 \xC2\xB7 60 Hz");
		CHECK(format(741, 1.0f / 60.0f) == "12.35 s \xC2\xB7 step 741 \xC2\xB7 60 Hz");
		CHECK(format(3, 0.02f) == "0.06 s \xC2\xB7 step 3 \xC2\xB7 50 Hz");
		CHECK(format(3600, 1.0f / 60.0f) == "1:00.00 \xC2\xB7 step 3600 \xC2\xB7 60 Hz");
		CHECK(format(7410, 1.0f / 60.0f) == "2:03.50 \xC2\xB7 step 7410 \xC2\xB7 60 Hz");
		CHECK(format(1, 1.0f / 144.0f) == "0.01 s \xC2\xB7 step 1 \xC2\xB7 144 Hz");
		// Never past the buffer.
		CHECK(EditorLayer::FormatPlayClock(text.data(), 5, 741, 1.0f / 60.0f) == 5);
	}

	TEST_CASE("Scripted and frame-limited editors ignore the frame rate preferences")
	{
		EditorOptions options;
		options.MaxFrames = 1000;
		HarnessEditor editor({}, options);
		CHECK_FALSE(editor.Layer->IsThrottlingEnabled());
		SetFrameRatePreferences(editor, { { "IdleAfterSeconds", 0.2 }, { "IdleFrameRate", "15" }, { "UnfocusedIdleFrameRate", "5" },
			{ "ActiveFrameRate", "60" } });
		editor.Frames(3, 1.0f);
		CHECK_FALSE(editor.Layer->IsIdle());
		CHECK(editor.Host->FrameRateChanges == 0);
	}

	TEST_CASE("A longer idle delay holds the full rate that long")
	{
		HarnessEditor editor;
		SetFrameRatePreferences(editor, { { "IdleAfterSeconds", 2.0 } });
		editor.Frames(2);
		editor.Harness.MoveMouse(ImVec2(400.0f, 300.0f));
		editor.Frames(1);
		editor.Frames(1, 1.5f);
		CHECK(editor.Host->MaxFrameRate == 0);
		CHECK_FALSE(editor.Layer->IsIdle());
		editor.Frames(1, 0.6f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		CHECK(editor.Layer->IsIdle());
	}

	TEST_CASE("The path-traced view takes a sample a frame while somebody works, more at rest, less behind another program")
	{
		HarnessEditor editor;
		const EditorViewport& viewport = editor.Context().GetViewport();
		SetFrameRatePreferences(editor, { { "IdleAfterSeconds", 1.0 } });
		editor.Frames(2);
		CHECK(viewport.GetPathTracingMilliseconds() == 0.0f);
		editor.Frames(1, 1.0f); // The first second counts as an agent's
		editor.Harness.MoveMouse(ImVec2(300.0f, 300.0f));
		editor.Frames(1);
		CHECK(viewport.GetPathTracingMilliseconds() == 0.0f);
		// At rest half a second after the last input, before the editor idles.
		editor.Frames(1, 0.4f);
		CHECK(viewport.GetPathTracingMilliseconds() == 0.0f);
		editor.Frames(1, 0.3f);
		CHECK_FALSE(editor.Layer->IsIdle());
		CHECK(viewport.GetPathTracingMilliseconds() == EditorViewport::c_RestingPathTracingMilliseconds);
		editor.Frames(1, 1.0f);
		REQUIRE(editor.Layer->IsIdle());
		CHECK(viewport.GetPathTracingMilliseconds() == EditorViewport::c_RestingPathTracingMilliseconds);
		editor.Harness.MoveMouse(ImVec2(400.0f, 300.0f));
		editor.Frames(1);
		CHECK(viewport.GetPathTracingMilliseconds() == 0.0f);
		editor.Host->WindowFocused = false;
		editor.Frames(2, 1.0f);
		REQUIRE(editor.Layer->IsIdle());
		CHECK(viewport.GetPathTracingMilliseconds() == EditorViewport::c_UnfocusedPathTracingMilliseconds);
		editor.Host->WindowFocused = true;

		// An editor that never idles still has somebody who works in it or not.
		SetFrameRatePreferences(editor, { { "IdleAfterSeconds", 0.0 } });
		editor.Frames(1);
		editor.Frames(2, 1.0f);
		CHECK_FALSE(editor.Layer->IsIdle());
		CHECK(viewport.GetPathTracingMilliseconds() == EditorViewport::c_RestingPathTracingMilliseconds);
		editor.Harness.MoveMouse(ImVec2(500.0f, 300.0f));
		editor.Frames(1);
		CHECK(viewport.GetPathTracingMilliseconds() == 0.0f);
	}

	TEST_CASE("Idle after 0 never idles, and lifts an idle cap at once")
	{
		HarnessEditor editor;
		editor.Frames(2);
		editor.Frames(1, 1.0f);
		REQUIRE(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		SetFrameRatePreferences(editor, { { "IdleAfterSeconds", 0.0 } });
		editor.Frames(1);
		CHECK(editor.Host->MaxFrameRate == 0);
		// Ten seconds without input, focused and in the background.
		editor.Frames(10, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Host->WindowFocused = false;
		editor.Frames(3, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		CHECK_FALSE(editor.Layer->IsIdle());
		editor.Host->WindowFocused = true;
	}

	TEST_CASE("An active cap applies while busy, but steps and waiting commands run uncapped")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor;
		SetFrameRatePreferences(editor, { { "ActiveFrameRate", "60" } });
		editor.Frames(2);
		editor.Harness.MoveMouse(ImVec2(400.0f, 300.0f));
		editor.Frames(1);
		CHECK(editor.Host->MaxFrameRate == 60);
		editor.Run("play.start");
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 60);
		// Steps of a paused game run uncapped (an active cap applied whenever busy would read 60 here).
		editor.Run("play.pause", { { "paused", true } });
		editor.Frames(1, 1.0f);
		bool stepped = false;
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "play.step", { { "frames", 5 } },
			[&stepped](const EditorCommandResult& result) { stepped = result.Success; });
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		REQUIRE(editor.FramesUntil([&stepped]() { return stepped; }));
		editor.Frames(1, 1.0f);
		CHECK((editor.Host->MaxFrameRate == 60 || editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate));
		editor.Run("play.stop");
		// A command that waits for frames runs uncapped while pending.
		bool waited = false;
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "editor.wait", { { "frames", 3 } },
			[&waited](const EditorCommandResult& result) { waited = result.Success; });
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Frames(4, 1.0f);
		CHECK(waited);
		// Idle still lowers it.
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
	}

	TEST_CASE("Idle rates in front and in the background follow the preferences")
	{
		HarnessEditor editor;
		SetFrameRatePreferences(editor, { { "IdleFrameRate", "15" }, { "UnfocusedIdleFrameRate", "5" } });
		editor.Frames(2);
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == 15);
		editor.Host->WindowFocused = false;
		editor.Frames(1);
		CHECK(editor.Host->MaxFrameRate == 5);
		editor.Host->WindowFocused = true;
	}

	TEST_CASE("Frame rate preferences refuse values outside their choices and change nothing")
	{
		HarnessEditor editor;
		editor.Frames(2);
		editor.Frames(1, 1.0f);
		const uint64_t version = editor.Context().GetPreferences().GetVersion();
		const uint32_t cap = editor.Host->MaxFrameRate;
		for (const nlohmann::json& refused : { nlohmann::json { { "IdleFrameRate", "1" } }, nlohmann::json { { "ActiveFrameRate", "1000" } },
			nlohmann::json { { "IdleAfterSeconds", -1.0 } }, nlohmann::json { { "IdleAfterSeconds", 3601.0 } } })
		{
			CAPTURE(refused.dump());
			nlohmann::json value = c_DefaultFrameRatePreferences;
			value.update(refused);
			const EditorCommandResult result = editor.Layer->GetCommands().Execute(editor.Context(), "preferences.set",
				{ { "section", EditorFrameRate::c_SettingsSection }, { "value", value } });
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
		}
		editor.Frames(1);
		CHECK(editor.Context().GetPreferences().GetVersion() == version);
		CHECK(editor.Host->MaxFrameRate == cap);
		// Reset gives the defaults back.
		SetFrameRatePreferences(editor, { { "IdleFrameRate", "15" } });
		editor.Run("preferences.set", { { "section", EditorFrameRate::c_SettingsSection }, { "reset", true } });
		CHECK(EditorFrameRate::GetPolicy(editor.Context().GetPreferences()) == EditorFrameRate::Policy());
	}

	TEST_CASE("editor.status reports the frame rate preferences, and editor.perf the frame intervals")
	{
		HarnessEditor editor;
		editor.Frames(2);
		nlohmann::json frameRate = editor.Run("editor.status", { { "sections", { "editor" } } })["editor"]["frameRate"];
		CHECK(frameRate["idleAfterSeconds"] == 0.5);
		CHECK(frameRate["idleFrameRate"] == 30);
		CHECK(frameRate["unfocusedIdleFrameRate"] == 10);
		CHECK(frameRate["activeFrameRate"] == 0);
		SetFrameRatePreferences(editor, { { "IdleAfterSeconds", 3.0 }, { "IdleFrameRate", "20" }, { "UnfocusedIdleFrameRate", "15" },
			{ "ActiveFrameRate", "120" } });
		editor.Frames(1);
		frameRate = editor.Run("editor.status", { { "sections", { "editor" } } })["editor"]["frameRate"];
		CHECK(frameRate["idleAfterSeconds"] == 3.0);
		CHECK(frameRate["idleFrameRate"] == 20);
		CHECK(frameRate["unfocusedIdleFrameRate"] == 15);
		CHECK(frameRate["activeFrameRate"] == 120);

		// Profiled frames 2 ms apart (the harness's frames are not profiled by themselves): editor.perf's interval says so.
		FrameProfiler& profiler = FrameProfiler::Get();
		profiler.Reset();
		for (int frame = 0; frame < 10; frame++)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			profiler.BeginFrame();
			editor.Frames(1);
			profiler.EndFrame(0.001);
		}
		const nlohmann::json interval = editor.Run("editor.perf", { { "frames", 8 } })["interval"];
		for (const char* key : { "avgMs", "p50Ms", "p95Ms", "maxMs" })
			CHECK_MESSAGE(interval.contains(key), key);
		CHECK(interval["p50Ms"].get<double>() >= 2.0);
		profiler.Reset();
	}

	TEST_CASE("The status bar's pills fit side by side in a narrow window: compact at 150% while all show, full again with room")
	{
		const std::filesystem::path sessions = CreateTemporaryDirectory("StatusPillsSessions");
		ScopedEnvironmentVariable sessionOverride("STRATA_SESSION_DIR", FileSystem::ToUTF8(sessions));
		// 1600 x 900 pixels at 150%: about 1067 points of status bar, two thirds of the editor's 1600x900 window at that scale.
		const ImVec2 display(1600.0f, 900.0f);
		HarnessEditor editor({ display, 1.5f }, WithFeatureProject("StatusPills"), {}, true);
		editor.Frames(2);
		RpcClient first;
		RpcClient second;
		ShowEveryStatusPill(editor, sessions, first, second);

		// Their full texts would not fit: every pill shows, in its compact form (the details are in the tooltips).
		const float right = CheckPillsSideBySide(c_EveryStatusPill);
		CHECK(right <= display.x);
		MESSAGE("Free: " << display.x - right << " of " << display.x << " pixels");
		const Ref<ScriptEngine> engine = editor.Context().GetScriptEngine();
		REQUIRE(engine);
		CHECK(editor.GetPillText("Status.PlayState") == "Playing");
		CHECK(editor.GetPillText("Status.Frame").find("job") == std::string::npos);
		CHECK(editor.GetPillText("Status.Assets").find(" MB") == std::string::npos);
		CHECK(editor.GetPillText("Status.Automation") == "2 agents");
		CHECK(editor.GetPillText("Status.Scripts") == fmt::format("{} classes", engine->GetClasses().size()));
		CHECK(editor.GetPillText("Status.InputHolds") == "3 held");

		// With the holds released there is room for the full texts again.
		editor.RunToCompletion("input.releaseAll", { { "wait", false } });
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("Status.InputHolds").has_value());
		CHECK(CheckPillsSideBySide({ "Status.PlayState", "Status.Frame", "Status.Assets", "Status.Automation", "Status.Scripts", "Status.Errors" })
			<= display.x);
		CHECK(editor.GetPillText("Status.Frame").find("job") != std::string::npos);
		CHECK(editor.GetPillText("Status.Automation") == "2 agents \xC2\xB7 Claude Code");
		CHECK(editor.GetPillText("Status.Scripts").starts_with(engine->GetModuleName() + " \xC2\xB7 "));
		editor.Run("play.stop");
	}

	TEST_CASE("In the editor's 1600x900 window the status bar's pills keep their full texts at 150% and at 100% while all show")
	{
		// The window --windowed opens (a laptop's): 1600 x 900 points, 2400 x 1350 pixels at 150%.
		const ImGuiHarness::Specification windows[] = { { ImVec2(2400.0f, 1350.0f), 1.5f }, { ImVec2(1600.0f, 900.0f), 1.0f } };
		for (const ImGuiHarness::Specification& window : windows)
		{
			CAPTURE(window.ContentScale);
			const std::filesystem::path sessions = CreateTemporaryDirectory("StatusPillsFullSessions");
			ScopedEnvironmentVariable sessionOverride("STRATA_SESSION_DIR", FileSystem::ToUTF8(sessions));
			HarnessEditor editor(window, WithFeatureProject("StatusPillsFull"), {}, true);
			editor.Frames(2);
			RpcClient first;
			RpcClient second;
			ShowEveryStatusPill(editor, sessions, first, second);

			CHECK(CheckPillsSideBySide(c_EveryStatusPill) <= window.DisplaySize.x);
			CHECK(editor.GetPillText("Status.Automation") == "2 agents \xC2\xB7 Claude Code");
			CHECK(editor.GetPillText("Status.InputHolds") == "Holds W, LeftShift, Mouse Left");
			CHECK(editor.GetPillText("Status.Scripts").starts_with(editor.Context().GetScriptEngine()->GetModuleName()));
			editor.Run("play.stop");
		}
	}

	TEST_CASE("The frame pill keeps one width whatever its numbers show, so the pills after it stay in place")
	{
		// The owner's report: the frame rate went from 30 (idle) to 120 and back all the time, and each change of its width
		// pushed the pills after it. Frame rates, frame times and job counts far apart, idle or not, in the full and the
		// compact form, at 100% and 150%: the pill keeps its width and the next pill its place.
		struct Window
		{
			ImGuiHarness::Specification Specification;
			bool Compact = false;
		};
		const Window windows[] = { { { ImVec2(1600.0f, 900.0f), 1.0f }, false }, { { ImVec2(2400.0f, 1350.0f), 1.5f }, false },
			{ { ImVec2(340.0f, 900.0f), 1.0f }, true }, { { ImVec2(500.0f, 900.0f), 1.5f }, true } };
		for (const Window& window : windows)
		{
			CAPTURE(window.Specification.ContentScale);
			CAPTURE(window.Specification.DisplaySize.x);
			// Background threads for the jobs the pill counts.
			ScopedJobSystem jobSystem(2, 1);
			HarnessEditor editor(window.Specification);
			REQUIRE(editor.Layer->IsThrottlingEnabled());
			editor.Layer->DismissLauncher();
			editor.Frames(2);

			// Frames at a rate, each taking `workSeconds`, with the mouse moving (busy) or still for longer than the idle delay;
			// enough of them for the averages (frame rate, work time and jobs, over 60 frames) to settle.
			const auto settle = [&](float framesPerSecond, double workSeconds, bool idle)
			{
				editor.Host->FrameWorkTime = workSeconds;
				if (idle)
					editor.Frames(1, static_cast<float>(EditorFrameRate::c_DefaultIdleAfterSeconds) + 0.25f);
				for (int frame = 0; frame < 80; frame++)
				{
					if (!idle)
					{
						const ImVec2& display = window.Specification.DisplaySize;
						editor.Harness.MoveMouse(ImVec2(display.x * 0.5f + static_cast<float>(frame % 2), display.y * 0.5f));
					}
					editor.Frames(1, 1.0f / framesPerSecond);
				}
				CHECK(editor.Layer->IsIdle() == idle);
			};
			struct Placement
			{
				std::string Text;
				float FrameRight = 0.0f;
				float NextLeft = 0.0f;
				// Where the numbers end: right-aligned in their slots, they end in place, beside their units.
				float MillisecondsRight = 0.0f;
				float FramesPerSecondRight = 0.0f;
				float JobsRight = 0.0f;
			};
			const auto measure = [&](bool idle)
			{
				const std::optional<UI::ItemProbe::Item> frame = UI::ItemProbe::Find("Status.Frame");
				const std::optional<UI::ItemProbe::Item> next = UI::ItemProbe::Find("Status.Automation");
				const std::optional<UI::ItemProbe::Item> icon = UI::ItemProbe::Find("Status.FrameIcon");
				const std::optional<UI::ItemProbe::Item> milliseconds = UI::ItemProbe::Find("Status.Frame.Milliseconds");
				const std::optional<UI::ItemProbe::Item> framesPerSecond = UI::ItemProbe::Find("Status.Frame.FPS");
				const std::optional<UI::ItemProbe::Item> jobs = UI::ItemProbe::Find("Status.Frame.Jobs");
				REQUIRE(frame.has_value());
				REQUIRE(next.has_value());
				REQUIRE(icon.has_value());
				REQUIRE(milliseconds.has_value());
				REQUIRE(framesPerSecond.has_value());
				MESSAGE("'" << frame->Text << "' to " << frame->Max.x << ", the next pill from " << next->Min.x);
				// Idle is told by the icon: the moon in place of the gauge.
				CHECK(icon->Text == (idle ? Icons::Moon : Icons::Gauge));
				// The compact form leaves the jobs out (their unit is then not drawn in this frame).
				CHECK((frame->Text.find("job") == std::string::npos) == window.Compact);
				CHECK((jobs.has_value() && jobs->Frame == frame->Frame) == !window.Compact);
				return Placement { frame->Text, frame->Max.x, next->Min.x, milliseconds->Max.x, framesPerSecond->Max.x, window.Compact ? 0.0f : jobs->Max.x };
			};
			// The jobs part of the full form, exactly (with no padding in the probe's text).
			const auto checkJobs = [&](const Placement& placement, std::string_view expected)
			{
				if (!window.Compact)
					CHECK(placement.Text.ends_with(expected));
			};

			settle(9.0f, 0.0004, false);
			const Placement first = measure(false);
			CHECK(first.Text.starts_with("0.4 ms \xC2\xB7 9 FPS"));
			checkJobs(first, "\xC2\xB7 0 jobs");
			settle(1200.0f, 0.120, true);
			const Placement idleFast = measure(true);
			CHECK(idleFast.Text.starts_with("120.0 ms \xC2\xB7 1200 FPS"));
			checkJobs(idleFast, "\xC2\xB7 0 jobs");

			// Jobs in flight on the background threads (running and queued), held until the measurements are taken.
			std::atomic<bool> release = false;
			std::vector<JobHandle> jobs;
			struct ReleaseJobs
			{
				std::atomic<bool>& Release;
				std::vector<JobHandle>& Jobs;
				~ReleaseJobs()
				{
					Release = true;
					JobSystem::WaitAll(Jobs);
				}
			} releaseJobs { release, jobs };
			for (int job = 0; job < 25; job++)
			{
				jobs.push_back(JobSystem::Submit([&release]()
				{
					while (!release)
						std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}, JobPriority::Background));
			}
			settle(1200.0f, 0.0004, false);
			const Placement withJobs = measure(false);
			CHECK(withJobs.Text.starts_with("0.4 ms \xC2\xB7 1200 FPS"));
			checkJobs(withJobs, "\xC2\xB7 25 jobs");
			settle(9.0f, 0.120, true);
			const Placement idleWithJobs = measure(true);
			CHECK(idleWithJobs.Text.starts_with("120.0 ms \xC2\xB7 9 FPS"));
			checkJobs(idleWithJobs, "\xC2\xB7 25 jobs");

			for (const Placement& placement : { idleFast, withJobs, idleWithJobs })
			{
				CAPTURE(placement.Text);
				CHECK(placement.FrameRight == first.FrameRight);
				CHECK(placement.NextLeft == first.NextLeft);
				CHECK(placement.MillisecondsRight == doctest::Approx(first.MillisecondsRight));
				CHECK(placement.FramesPerSecondRight == doctest::Approx(first.FramesPerSecondRight));
				CHECK(placement.JobsRight == doctest::Approx(first.JobsRight));
			}

			// Hovered, the tooltip says on its last line whether the editor idles: the editor goes idle while the pointer rests on
			// the pill, and that line changes in place, moving none of the lines above it.
			const std::optional<UI::ItemProbe::Item> pill = UI::ItemProbe::Find("Status.Frame");
			REQUIRE(pill.has_value());
			editor.Harness.MoveMouse(pill->GetCenter());
			editor.Frames(8, 0.1f);
			REQUIRE(editor.Layer->IsIdle());
			std::optional<UI::ItemProbe::Item> tooltip = UI::ItemProbe::Find("Status.FrameTooltip");
			REQUIRE(tooltip.has_value());
			CHECK(tooltip->Text.ends_with("\nNow: idle (the moon), redrawing less often until input."));
			// The frame the input arrives in wakes the editor; the pill shows it from the next.
			editor.Harness.MoveMouse(ImVec2(pill->GetCenter().x + 1.0f, pill->GetCenter().y));
			editor.Frames(2, 0.05f);
			CHECK_FALSE(editor.Layer->IsIdle());
			tooltip = UI::ItemProbe::Find("Status.FrameTooltip");
			REQUIRE(tooltip.has_value());
			CHECK(tooltip->Text.ends_with("\nNow: at the full rate (the gauge)."));
		}
	}

	TEST_CASE("A number's slot holds every digit at its widest, in the editor's fonts at 100% and 150%")
	{
		// The slots are measured with the font's widest digit: a font's digits need not all be as wide as each other, and a slot
		// measured with one digit could then be too narrow for another (Inter's "8.4" and "7.3" differ in width). Measured a digit
		// alone, Inter's widest digits all round to 7 pixels at 100%, yet "4444" is a pixel wider than "0000": the slot is the
		// widest of the whole patterns.
		for (const float scale : { 1.0f, 1.5f })
		{
			CAPTURE(scale);
			HarnessEditor editor({ ImVec2(1600.0f, 900.0f), scale });
			editor.Frames(2);
			editor.Harness.Frame([&]()
			{
				for (const UI::EditorFont font : { UI::EditorFont::Regular, UI::EditorFont::Mono })
				{
					CAPTURE(static_cast<int>(font));
					UI::PushFont(font, UI::TextSize::Caption);
					std::string widths;
					for (char digit = '0'; digit <= '9'; digit++)
						widths += fmt::format("{}:{} ", digit, ImGui::CalcTextSize(&digit, &digit + 1).x);
					MESSAGE("Digit widths: " << widths);
					for (const std::string_view pattern : { "000.0", "0000", "000", "00.00", "000.00", "0000.0" })
					{
						CAPTURE(pattern);
						const float slot = UI::CalcDigitsWidth(pattern);
						float widest = 0.0f;
						for (char digit = '0'; digit <= '9'; digit++)
						{
							std::string text(pattern);
							std::replace(text.begin(), text.end(), '0', digit);
							const float width = ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
							CHECK(width <= slot);
							widest = std::max(widest, width);
						}
						// No wider than it needs to be.
						CHECK(widest == slot);
					}
					// A count's slot has as many digits as its largest value.
					CHECK(UI::CalcCountWidth(0) == UI::CalcDigitsWidth("0"));
					CHECK(UI::CalcCountWidth(9) == UI::CalcDigitsWidth("0"));
					CHECK(UI::CalcCountWidth(10) == UI::CalcDigitsWidth("00"));
					CHECK(UI::CalcCountWidth(15710) == UI::CalcDigitsWidth("00000"));
					ImGui::PopFont();
				}
			});
		}
	}

	TEST_CASE("A pill of slots keeps its width and its units in place, its numbers right-aligned")
	{
		// The status bar's pills of changing numbers (frame, assets, saving, build) are drawn so: a number right-aligned in its
		// slot, so that it ends in place beside its unit, which stays put; the item after the pill too.
		ImGuiHarness harness;
		struct Placement
		{
			float PillRight = 0.0f;
			float NumberRight = 0.0f;
			float UnitLeft = 0.0f;
			float NextLeft = 0.0f;
		};
		const auto draw = [&harness](std::string_view number)
		{
			harness.Frame([number]()
			{
				ImGui::Begin("Slots");
				const std::array<UI::TextSlot, 2> slots = {
					UI::TextSlot { number, UI::CalcDigitsWidth("000"), true, "Slots.Number" }, UI::TextSlot { " s", 0.0f, false, "Slots.Unit" }
				};
				UI::Pill("Slots.Pill", Icons::Hammer, slots, UI::GetThemeColors().Info);
				ImGui::SameLine();
				UI::Pill("Slots.Next", Icons::FileCode, "Next", UI::GetThemeColors().TextSecondary);
				ImGui::End();
			});
			const std::optional<UI::ItemProbe::Item> pill = UI::ItemProbe::Find("Slots.Pill");
			const std::optional<UI::ItemProbe::Item> drawn = UI::ItemProbe::Find("Slots.Number");
			const std::optional<UI::ItemProbe::Item> unit = UI::ItemProbe::Find("Slots.Unit");
			const std::optional<UI::ItemProbe::Item> next = UI::ItemProbe::Find("Slots.Next");
			REQUIRE(pill.has_value());
			REQUIRE(drawn.has_value());
			REQUIRE(unit.has_value());
			REQUIRE(next.has_value());
			CHECK(pill->Text == std::string(number) + " s");
			CHECK(drawn->Text == number);
			CHECK(unit->Text == " s");
			return Placement { pill->Max.x, drawn->Max.x, unit->Min.x, next->Min.x };
		};
		const Placement one = draw("1");
		CHECK(one.NumberRight == doctest::Approx(one.UnitLeft));
		for (const std::string_view number : { "8", "45", "100", "999" })
		{
			CAPTURE(number);
			const Placement placement = draw(number);
			CHECK(placement.PillRight == one.PillRight);
			CHECK(placement.NumberRight == doctest::Approx(one.NumberRight));
			CHECK(placement.UnitLeft == one.UnitLeft);
			CHECK(placement.NextLeft == one.NextLeft);
		}
		// A number wider than its slot widens it: nothing is cut.
		const Placement wider = draw("12345");
		CHECK(wider.PillRight > one.PillRight);
		CHECK(wider.UnitLeft > one.UnitLeft);
	}

	TEST_CASE("The status bar counts unread errors and opens the Console")
	{
		// The status bar belongs to the editor past the launcher.
		HarnessEditor editor;
		editor.Layer->DismissLauncher();
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Status.Errors").has_value());
		editor.Layer->GetPanels().SetOpen(EditorPanels::c_Console, false);
		ST_ERROR("EditorUITests: an error for the status bar");
		editor.Frames(1);
		const ConsolePanel* console = editor.Layer->GetPanels().Get<ConsolePanel>(EditorPanels::c_Console);
		REQUIRE(console);
		CHECK(console->GetUnreadErrors() == 1);
		REQUIRE(UI::ItemProbe::Find("Status.Errors").has_value());

		// The Console appears, is read on the frame after (not on the one it appears in, see the next test), and the status
		// bar, drawn before the panels, drops the pill in the frame after that.
		REQUIRE(editor.Click("Status.Errors"));
		editor.Frames(3);
		CHECK(editor.Layer->GetPanels().IsOpen(EditorPanels::c_Console));
		CHECK(console->GetUnreadErrors() == 0);
		CHECK_FALSE(UI::ItemProbe::Find("Status.Errors").has_value());
	}

	TEST_CASE("Errors logged before the first frame reach the errors pill")
	{
		// A project that cannot be opened is reported while the editor starts, before the Console was ever drawn. Its
		// window takes the focus on the frame it appears in, before its dock node shows the Content Browser's tab instead:
		// that is no reading of the error.
		EditorOptions options;
		options.ProjectPath = CreateTemporaryDirectory("EditorUIStartupError") / "Missing";
		HarnessEditor editor({}, options);
		// Without a project the launcher shows (and says why, see Editor.Launcher); the status bar is the editor's.
		editor.Layer->DismissLauncher();
		editor.Frames(3);
		const ConsolePanel* console = editor.Layer->GetPanels().Get<ConsolePanel>(EditorPanels::c_Console);
		REQUIRE(console);
		CHECK(console->GetUnreadErrors() >= 1);
		CHECK(editor.GetPillColor("Status.Errors") == ToColor(UI::GetThemeColors().Error));
		ImGuiWindow* window = editor.FindPanelWindow(EditorPanels::c_Console);
		REQUIRE(window);
		CHECK(window->Hidden);

		REQUIRE(editor.Click("Status.Errors"));
		editor.Frames(3);
		CHECK_FALSE(window->Hidden);
		CHECK(console->GetUnreadErrors() == 0);
		CHECK_FALSE(UI::ItemProbe::Find("Status.Errors").has_value());
	}

	TEST_CASE("The automation pill tells whether and why tools cannot control the editor")
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		{
			// --no-automation: off, as asked. The status bar is the editor's, not the launcher's.
			HarnessEditor editor;
			editor.Layer->DismissLauncher();
			editor.Frames(2);
			CHECK(editor.GetPillColor("Status.Automation") == ToColor(colors.TextSecondary));
		}
		{
			// Asked for, but it cannot start: its session file cannot be written (the session directory would be inside a
			// file). The pill is an error that leads to the Console.
			const std::filesystem::path blocker = CreateTemporaryDirectory("EditorUIAutomationFailure") / "File";
			REQUIRE(FileSystem::WriteText(blocker, "not a directory"));
			ScopedEnvironmentVariable sessions("STRATA_SESSION_DIR", FileSystem::ToUTF8(blocker / "Sessions"));
			HarnessEditor editor({}, {}, {}, true);
			editor.Layer->DismissLauncher();
			editor.Frames(2);
			CHECK(editor.GetPillColor("Status.Automation") == ToColor(colors.Error));
			editor.Layer->GetPanels().SetOpen(EditorPanels::c_Console, false);
			editor.Frames(1);
			REQUIRE(editor.Click("Status.Automation"));
			editor.Frames(2);
			CHECK(editor.Layer->GetPanels().IsOpen(EditorPanels::c_Console));
		}
	}

	TEST_CASE("Automation requests keep the full frame rate for a second")
	{
		const std::filesystem::path sessions = CreateTemporaryDirectory("EditorUIAutomationSessions");
		ScopedEnvironmentVariable sessionOverride("STRATA_SESSION_DIR", FileSystem::ToUTF8(sessions));
		HarnessEditor editor({}, {}, {}, true);
		editor.Layer->DismissLauncher(); // The status bar is the editor's, not the launcher's
		editor.Frames(2);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		CHECK(editor.GetPillColor("Status.Automation") == ToColor(colors.TextSecondary)); // Listening, no client yet

		const std::vector<EditorSessionInfo> found = EditorSession::FindSessions(sessions);
		REQUIRE(found.size() == 1);
		RpcClient client;
		REQUIRE_MESSAGE(client.Connect(found[0].Address, found[0].Port, found[0].Token, std::chrono::milliseconds(5000)), client.GetLastError());
		editor.Frames(1, 1.0f);
		REQUIRE(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		CHECK(editor.GetPillColor("Status.Automation") == ToColor(colors.Info)); // A client is connected

		// A tool's request: the editor answers it in its frames, at the full rate, and stays there for a second.
		std::future<RpcResult> call = std::async(std::launch::async, [&client]() { return client.Call("editor.status", nlohmann::json::object(),
			std::chrono::milliseconds(10000)); });
		REQUIRE(editor.FramesUntil([&call]() { return call.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; }));
		CHECK(call.get().IsSuccess());
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Frames(1, 0.5f);
		CHECK(editor.Host->MaxFrameRate == 0);
		editor.Frames(1, 0.6f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		client.Close();
	}

	TEST_CASE("Loading assets keep the full frame rate")
	{
		HarnessEditor editor({}, WithFeatureProject("EditorUILoading"));
		// The feature scene's effects play in the Scene view (Play All) and keep the editor at its busy rate; this checks other
		// activity, so only the selection's effects play (none is selected).
		editor.Run("vfx.preview", { { "all", false } });
		editor.Frames(2);
		editor.Frames(1, 1.0f);
		REQUIRE(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);

		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		AssetHandle unloaded = UUID::Null();
		for (const AssetMetadata& metadata : assets->GetAllMetadata())
		{
			if (!metadata.IsBuiltin() && assets->GetAssetState(metadata.Handle) == AssetState::Unloaded)
			{
				unloaded = metadata.Handle;
				break;
			}
		}
		REQUIRE(unloaded.IsValid());
		// Requested after the asset manager's update in the frame: still loading when the frame chooses its rate.
		editor.FrameWith([&]() { assets->GetAsset(unloaded); }, 1.0f);
		CHECK(assets->GetAssetState(unloaded) == AssetState::Loading);
		CHECK(editor.Host->MaxFrameRate == 0);
		REQUIRE(editor.FramesUntil([&]() { return assets->GetAssetState(unloaded) != AssetState::Loading; }));
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
	}

	TEST_CASE("The assets pill turns red when an asset fails to load")
	{
		EditorOptions options = WithFeatureProject("EditorUIFailedAsset");
		// An image that is none: it fails to import, and so to load.
		REQUIRE(FileSystem::WriteText(options.ProjectPath.parent_path() / "Assets" / "Textures" / "Broken.png", "not a PNG"));
		HarnessEditor editor({}, options);
		editor.Frames(2);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		CHECK(editor.GetPillColor("Status.Assets") == ToColor(colors.TextSecondary));

		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		AssetHandle broken = UUID::Null();
		REQUIRE(editor.FramesUntil([&]()
		{
			broken = assets->FindAssetByPath("Textures/Broken.png");
			if (!broken.IsValid())
				return false;
			assets->GetAsset(broken);
			return assets->GetAssetState(broken) == AssetState::Failed;
		}));
		editor.Frames(1);
		CHECK(editor.GetPillColor("Status.Assets") == ToColor(colors.Error));
	}

	TEST_CASE("The scripts pill offers to build scripts that are not built, and script builds keep the full frame rate")
	{
		// The test executable stands in for CMake (it builds nothing, see TestMain.cpp).
		ScopedEnvironmentVariable fakeCMake("STRATA_TEST_FAKE_CMAKE", "succeed");
		EditorOptions options = WithFeatureProject("EditorUIScripts");
		options.ScriptBuild = MakeFakeScriptBuild();
		// The test build builds the feature project's scripts; this copy gets a script build of its own.
		const std::filesystem::path scripts = options.ProjectPath.parent_path() / "Scripts";
		REQUIRE(FileSystem::CreateDirectories(scripts));
		REQUIRE(FileSystem::WriteText(scripts / "CMakeLists.txt", "# Built by the stand-in for CMake\n"));
		HarnessEditor editor({}, options);
		// The feature scene's effects play in the Scene view (Play All) and keep the editor at its busy rate; this checks other
		// activity, so only the selection's effects play (none is selected).
		editor.Run("vfx.preview", { { "all", false } });
		editor.Frames(2);
		CHECK(editor.GetPillColor("Status.Scripts") == ToColor(UI::GetThemeColors().Warning));

		// Clicking the pill builds them, as does the toolbar's Build Scripts.
		const ScriptBuilder& builder = editor.Context().GetScriptBuilder();
		REQUIRE(editor.Click("Status.Scripts"));
		REQUIRE(editor.FramesUntil([&builder]() { return !builder.IsRunning() && builder.GetLastResult().ID != 0; }));
		const uint64_t firstBuild = builder.GetLastResult().ID;
		REQUIRE(editor.Click("Toolbar.BuildScripts"));
		REQUIRE(editor.FramesUntil([&builder, firstBuild]() { return !builder.IsRunning() && builder.GetLastResult().ID > firstBuild; }));

		// A running build keeps the frame rate up, also without a command waiting for it.
		editor.Frames(1, 1.0f);
		REQUIRE(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
		std::string error;
		REQUIRE_MESSAGE(editor.Context().BuildScripts(&error), error);
		editor.Frames(1, 1.0f);
		CHECK(builder.IsRunning());
		CHECK(editor.Host->MaxFrameRate == 0);
		REQUIRE(editor.FramesUntil([&builder]() { return !builder.IsRunning(); }));
		editor.Frames(1, 1.0f);
		CHECK(editor.Host->MaxFrameRate == EditorFrameRate::c_DefaultIdleFrameRate);
	}

	TEST_CASE("The scripts pill names the loaded module and counts its classes")
	{
		HarnessEditor editor({}, WithFeatureProject("EditorUIScriptClasses"));
		editor.Frames(2);

		// A module with one class says so in the singular.
		editor.Run("script.load", { { "path", FileSystem::ToUTF8(GetTestScriptModule(STRATA_TEST_SCRIPTS_NEWERSDK)) } });
		editor.Frames(1);
		CHECK(editor.GetPillText("Status.Scripts") == "NewerSDK \xC2\xB7 1 class");

		// Another module replaces it; more classes are counted in the plural.
		editor.Run("script.load", { { "path", FileSystem::ToUTF8(GetTestScriptModule(STRATA_TEST_SCRIPTS_FAULTS)) } });
		editor.Frames(1);
		const Ref<ScriptEngine>& engine = editor.Context().GetScriptEngine();
		REQUIRE(engine);
		REQUIRE(engine->GetClasses().size() > 1);
		CHECK(editor.GetPillText("Status.Scripts") == fmt::format("{} \xC2\xB7 {} classes", engine->GetModuleName(), engine->GetClasses().size()));
	}

	TEST_CASE("The frame time is what frames take, not the interval of the idle frame rate")
	{
		HarnessEditor editor;
		// Idle at 30 frames per second: a frame every 33 ms, each taking 4 ms.
		editor.Host->FrameWorkTime = 0.004;
		editor.Frames(90, 1.0f / 30.0f);
		REQUIRE(editor.Layer->IsIdle());
		const EditorFrameStats& frame = editor.Layer->GetFrameStats();
		CHECK(frame.WorkMilliseconds == doctest::Approx(4.0f));
		CHECK(frame.FramesPerSecond == doctest::Approx(30.0f).epsilon(0.02));
		CHECK(frame.Idle);
		const nlohmann::json status = editor.Run("editor.status", { { "sections", { "editor" } } });
		CHECK(status["editor"]["frameRate"]["frameMilliseconds"].get<double>() == doctest::Approx(4.0));
		// editor.wait reports the same measurement, recorded per frame from the host.
		CHECK(editor.Context().GetLastFrameTime() == doctest::Approx(4.0));
	}

	TEST_CASE("The statistics' ray tracing line says why there is none, or what the structures take")
	{
		AccelerationStructureStats stats;
		CHECK(ViewportToolbar::FormatRayTracing("Ray tracing is switched off (--no-ray-tracing)", false, stats) == "Ray tracing is switched off (--no-ray-tracing)");
		CHECK(ViewportToolbar::FormatRayTracing("", false, stats) == "ray tracing ready, not used");
		stats.Structures = 192;
		stats.StructureBytes = 15'000'000;
		CHECK(ViewportToolbar::FormatRayTracing("", true, stats) == "ray tracing: 192 structures, 14.3 MB");
		stats.Waiting = 64;
		stats.Failed = 1;
		CHECK(ViewportToolbar::FormatRayTracing("", true, stats) == "ray tracing: 192 structures, 14.3 MB, 64 waiting, 1 failed");
		stats.Dynamic = 3;
		CHECK(ViewportToolbar::FormatRayTracing("", true, stats) == "ray tracing: 192 structures (3 of characters), 14.3 MB, 64 waiting, 1 failed");
	}

	TEST_CASE("The viewport's chips are in a toolbar above its image, never over what the game draws")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIViewportToolbar"));
		editor.Frames(2);
		// What game-ui draws of the active scene's screen-space canvases (elements with an image or a text) where a view shows
		// them: laid out for `screen`, the game's screen in the image's pixels, mapped into the panel through `area`.
		const auto getUIRects = [&editor](const UIScreen& screen, const ViewportImageArea& area)
		{
			std::vector<std::pair<ImVec2, ImVec2>> rects;
			Scene& scene = *editor.Context().GetActiveScene();
			if (!GameUIScene::HasCanvases(scene))
				return rects;
			GameUIScene& ui = GameUIScene::Get(scene);
			for (const UICanvasView& view : ui.EnsureLayout(screen))
			{
				if (view.WorldSpace)
					continue;
				for (uint32_t element = 0; element < ui.GetElementCount(view); element++)
				{
					if (!ui.IsElementVisible(view, element) || !scene.GetRegistry().any_of<UIImageComponent, UITextComponent>(ui.GetElementEntity(view, element)))
						continue;
					const UIBox box = ui.GetVisibleBox(view, element);
					if (!(box.Size.x > 0.0f && box.Size.y > 0.0f))
						continue;
					const glm::vec2 min = area.Min + box.Min * view.Scale / area.PixelScale;
					const glm::vec2 max = area.Min + box.GetMax() * view.Scale / area.PixelScale;
					rects.emplace_back(ImVec2(min.x, min.y), ImVec2(max.x, max.y));
				}
			}
			return rects;
		};
		const auto checkChips = [](std::initializer_list<const char*> chips, const char* imageKey, const std::vector<std::pair<ImVec2, ImVec2>>& uiRects)
		{
			const std::optional<UI::ItemProbe::Item> image = UI::ItemProbe::Find(imageKey);
			REQUIRE(image.has_value());
			REQUIRE(image->Max.y > image->Min.y);
			for (const char* key : chips)
			{
				CAPTURE(key);
				const std::optional<UI::ItemProbe::Item> chip = UI::ItemProbe::Find(key);
				REQUIRE(chip.has_value());
				// Rectangles that do not intersect: the chip ends above the image's first row, so it covers nothing the game
				// draws in it (its screen-space text, its canvases).
				CHECK(chip->Max.y <= image->Min.y);
				for (const auto& [min, max] : uiRects)
				{
					CAPTURE(min.x);
					CAPTURE(min.y);
					CHECK((chip->Max.x <= min.x || max.x <= chip->Min.x || chip->Max.y <= min.y || max.y <= chip->Min.y));
				}
			}
		};
		const ViewportPanel* viewport = editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
		REQUIRE(viewport);
		// A HUD at the top left, where chips over the image were drawn (the feature menu's Play Button is at the top right).
		editor.Run("ui.create", { { "type", "text" }, { "name", "Score" }, { "anchor", "topLeft" }, { "position", { 8, 8 } } });
		// The Scene view with the game's UI shown, as edit mode lays it out (the view's image is the game's screen).
		editor.Run("viewport.setSettings", { { "gameUI", true } });
		editor.Frames(1);
		const std::vector<std::pair<ImVec2, ImVec2>> sceneUI = getUIRects(UIRectEdit::GetGameScreen(editor.Context()), viewport->GetImageArea());
		REQUIRE_FALSE(sceneUI.empty());
		checkChips({ "Viewport.Camera", "Viewport.Grid", "Viewport.Outline", "Viewport.Gizmos", "Viewport.Stats", "Viewport.PreviewLighting",
			"Viewport.GameUI", "Viewport.DebugView" }, "Viewport.Image", sceneUI);
		// The image keeps the panel's full width and starts below the toolbar.
		const ViewportImageArea& area = viewport->GetImageArea();
		CHECK(area.Min.y == doctest::Approx(UI::ItemProbe::Find("Viewport.Image")->Min.y));

		// Playing, the Game view comes forward: its chips are above its image too, also while the game has the input.
		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(2);
		REQUIRE(editor.Context().IsPlaying());
		const GameViewPanel* game = editor.Layer->GetPanels().Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(game);
		REQUIRE(game->IsShown());
		// The game's UI is laid out for the Game view's screen (the UI's input screen, at the rendered resolution).
		const std::vector<std::pair<ImVec2, ImVec2>> gameUI = getUIRects(GameUIScene::GetInputScreen().Screen, game->GetImageArea());
		REQUIRE_FALSE(gameUI.empty());
		checkChips({ "GameView.Resolution", "GameView.Stats" }, "GameView.Image", gameUI);
		REQUIRE(editor.Context().IsGameInputActive());
		const ViewportImageArea& gameImage = game->GetImageArea();
		editor.ClickAt(ImVec2(gameImage.Min.x + gameImage.Size.x * 0.5f, gameImage.Min.y + gameImage.Size.y * 0.5f));
		editor.Frames(1);
		REQUIRE(editor.Context().IsGameInputActive());
		checkChips({ "GameView.Resolution", "GameView.Stats" }, "GameView.Image", gameUI);
		REQUIRE(editor.Click("Toolbar.Stop"));
	}

	TEST_CASE("A Scene view too narrow for its chips' labels shows the last ones as icons, every one in reach")
	{
		const auto chipsOf = []()
		{
			std::vector<UI::ItemProbe::Item> chips;
			for (const char* key : { "Viewport.Camera", "Viewport.Grid", "Viewport.Outline", "Viewport.Gizmos", "Viewport.Stats",
				"Viewport.PreviewLighting", "Viewport.GameUI", "Viewport.CanvasMode", "Viewport.DebugView", "Viewport.Quality", "Viewport.GameCamera" })
			{
				const std::string name = key;
				CAPTURE(name);
				const std::optional<UI::ItemProbe::Item> chip = UI::ItemProbe::Find(key);
				REQUIRE(chip.has_value());
				chips.push_back(*chip);
			}
			return chips;
		};
		// Every chip ends within the image's width and above it, in the toolbar (the strip's clip rectangle would hide what
		// passes it), covers no other chip, and keeps its label for probes and tooltips.
		const auto checkInReach = [](const std::vector<UI::ItemProbe::Item>& chips)
		{
			const std::optional<UI::ItemProbe::Item> image = UI::ItemProbe::Find("Viewport.Image");
			REQUIRE(image.has_value());
			for (size_t index = 0; index < chips.size(); index++)
			{
				const UI::ItemProbe::Item& chip = chips[index];
				CAPTURE(chip.Text);
				CHECK(chip.Max.x <= image->Max.x);
				CHECK(chip.Max.y <= image->Min.y);
				for (size_t other = index + 1; other < chips.size(); other++)
				{
					CAPTURE(chips[other].Text);
					CHECK_FALSE((chip.Min.x < chips[other].Max.x && chips[other].Min.x < chip.Max.x && chip.Min.y < chips[other].Max.y
						&& chips[other].Min.y < chip.Max.y));
				}
			}
			CHECK(chips[1].Text == "Grid");
			return image->Max.x - image->Min.x;
		};
		// The rows the chips take: a chip starts one when it lies below the previous chip.
		const auto countRows = [](const std::vector<UI::ItemProbe::Item>& chips)
		{
			int rows = 1;
			for (size_t index = 1; index < chips.size(); index++)
				rows += chips[index].Min.y >= chips[index - 1].Max.y ? 1 : 0;
			return rows;
		};
		float fontSize = 0.0f;
		float wideWidth = 0.0f;
		{
			// The default layout of a 1600 x 900 window: the first chips keep their labels.
			HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIChipsWide"));
			editor.Harness.Frame([&]() { fontSize = ImGui::GetFontSize(); });
			editor.Frames(3);
			const std::vector<UI::ItemProbe::Item> chips = chipsOf();
			wideWidth = checkInReach(chips);
			CHECK(countRows(chips) == 1);
			CHECK(chips[0].Max.x - chips[0].Min.x > 2.5f * fontSize);
		}
		{
			// A small window leaves the Scene view a few hundred units: more chips are icons, the last one among them.
			HarnessEditor editor({ ImVec2(900.0f, 700.0f), 1.0f }, WithFeatureProject("EditorUIChipsNarrow"));
			editor.Frames(3);
			const std::vector<UI::ItemProbe::Item> chips = chipsOf();
			CHECK(checkInReach(chips) < wideWidth);
			CHECK(chips.back().Max.x - chips.back().Min.x <= 2.5f * fontSize);
			// A click on an icon still toggles its setting.
			const bool pilot = editor.Context().GetViewport().GetSettings().PilotGameCamera;
			REQUIRE(editor.Click("Viewport.GameCamera"));
			CHECK(editor.Context().GetViewport().GetSettings().PilotGameCamera != pilot);
		}
		// A view too narrow even for the icons puts the chips that pass it on rows under the first, the image under them.
		HarnessEditor editor({ ImVec2(720.0f, 700.0f), 1.0f }, WithFeatureProject("EditorUIChipsWrapped"));
		editor.Frames(3);
		const std::vector<UI::ItemProbe::Item> chips = chipsOf();
		checkInReach(chips);
		CHECK(countRows(chips) >= 2);
		const bool grid = editor.Context().GetViewport().GetSettings().ShowGrid;
		REQUIRE(editor.Click("Viewport.Grid"));
		CHECK(editor.Context().GetViewport().GetSettings().ShowGrid != grid);
		const bool pilot = editor.Context().GetViewport().GetSettings().PilotGameCamera;
		REQUIRE(editor.Click("Viewport.GameCamera"));
		CHECK(editor.Context().GetViewport().GetSettings().PilotGameCamera != pilot);
	}

	TEST_CASE("A window shrunk to almost nothing draws the panels without breaking ImGui's rules")
	{
		// A person can shrink the editor's window until the Scene view has no room under its toolbar, or the dock space none at
		// all. ImGui checks the layout code's use of its cursor and sizes: in Debug builds it asserts (the editor stops), in
		// others it logs the error and shows its error window, which would be in every screenshot. The errors are counted here.
		for (const ImVec2 size : { ImVec2(320.0f, 180.0f), ImVec2(176.0f, 48.0f), ImVec2(1.0f, 1.0f) })
		{
			CAPTURE(size.x);
			CAPTURE(size.y);
			// Declared first: the editor's last frames, as it closes, may still report.
			std::vector<std::string> errors;
			HarnessEditor editor({ size, 1.5f }, WithFeatureProject("EditorUITinyWindow"));
			ImGuiContext& imgui = *ImGui::GetCurrentContext();
			imgui.ErrorCallback = [](ImGuiContext*, void* userData, const char* message) { static_cast<std::vector<std::string>*>(userData)->push_back(message); };
			imgui.ErrorCallbackUserData = &errors;
			ImGui::GetIO().ConfigErrorRecoveryEnableAssert = false;
			editor.Frames(4);
			const std::string firstError = errors.empty() ? std::string() : errors.front();
			CHECK_MESSAGE(errors.empty(), firstError);
		}
	}

	TEST_CASE("The toolbar's tools and the viewport's chips change the viewport's settings")
	{
		HarnessEditor editor({}, WithFeatureProject("EditorUIToolbar"));
		editor.Frames(2);
		ViewportSettings& settings = editor.Context().GetViewport().GetSettings();
		ViewportToolSettings& toolSettings = editor.Context().GetViewport().GetToolSettings();
		// The selection outline carries the theme's accent, like selected rows.
		const ImVec4& accent = UI::GetThemeColors().Accent;
		CHECK(toolSettings.SelectionColor == glm::vec4(accent.x, accent.y, accent.z, accent.w));

		REQUIRE(editor.Click("Toolbar.Rotate"));
		CHECK(toolSettings.Gizmo == GizmoOperation::Rotate);
		REQUIRE(editor.Click("Toolbar.Scale"));
		CHECK(toolSettings.Gizmo == GizmoOperation::Scale);
		REQUIRE(editor.Click("Toolbar.Select"));
		CHECK(toolSettings.Gizmo == GizmoOperation::None);
		REQUIRE(editor.Click("Toolbar.Move"));
		CHECK(toolSettings.Gizmo == GizmoOperation::Translate);
		const GizmoSpace space = toolSettings.Space;
		REQUIRE(editor.Click("Toolbar.Space"));
		CHECK(toolSettings.Space != space);
		REQUIRE(editor.Click("Toolbar.Space"));
		CHECK(toolSettings.Space == space);
		REQUIRE_FALSE(toolSettings.Snap);
		REQUIRE(editor.Click("Toolbar.Snap"));
		CHECK(toolSettings.Snap);
		REQUIRE(editor.Click("Toolbar.Snap"));
		CHECK_FALSE(toolSettings.Snap);

		const auto toggles = [&](const char* chip, bool& value)
		{
			CAPTURE(chip);
			const bool before = value;
			REQUIRE(editor.Click(chip));
			CHECK(value != before);
			REQUIRE(editor.Click(chip));
			CHECK(value == before);
		};
		toggles("Viewport.Grid", settings.ShowGrid);
		toggles("Viewport.Outline", settings.ShowSelectionOutline);
		toggles("Viewport.Gizmos", settings.ShowSceneGizmos);
		toggles("Viewport.Stats", settings.ShowStats);
		// The camera chip opens the camera settings, which choose what skinned characters show while the scene is edited.
		REQUIRE(editor.Click("Viewport.Camera"));
		CHECK(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId));
		CHECK(toolSettings.EditPose == AnimationEditPose::ClipStart);
		REQUIRE(editor.Click("Viewport.EditPose.Rest"));
		CHECK(toolSettings.EditPose == AnimationEditPose::Rest);
		CHECK(editor.Context().GetJournal().GetEntries().back().Command == "viewport.setSettings");
		CHECK_FALSE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId));
		REQUIRE(editor.Click("Viewport.Camera"));
		REQUIRE(editor.Click("Viewport.EditPose.ClipStart"));
		CHECK(toolSettings.EditPose == AnimationEditPose::ClipStart);
	}

	TEST_CASE("The quality chip shows the preset in effect and its popup sets the Scene view's quality")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIQualityChip"));
		editor.Frames(2);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ViewportSettings& settings = editor.Context().GetViewport().GetSettings();
		// The feature project's Graphics Quality is Custom: the view follows it, unlit.
		REQUIRE(UI::ItemProbe::Find("Viewport.Quality").has_value());
		CHECK(UI::ItemProbe::Find("Viewport.Quality")->Text == "Custom");
		CHECK(UI::ItemProbe::Find("Viewport.Quality")->Color != ToColor(colors.Accent));

		// A preset of the view's own: lit, named after it, and what viewport.getSettings reports.
		REQUIRE(editor.Click("Viewport.Quality"));
		REQUIRE(UI::ItemProbe::Find("Viewport.Quality.Project").has_value());
		REQUIRE(editor.Click("Viewport.Quality.Ultra"));
		editor.Frames(1);
		CHECK(settings.Quality == ViewportQuality::Ultra);
		CHECK(UI::ItemProbe::Find("Viewport.Quality")->Text == "Ultra");
		CHECK(UI::ItemProbe::Find("Viewport.Quality")->Color == ToColor(colors.Accent));
		CHECK(editor.Run("viewport.getSettings")["quality"] == "ultra");
		// Back to the project's.
		REQUIRE(editor.Click("Viewport.Quality"));
		REQUIRE(editor.Click("Viewport.Quality.Project"));
		editor.Frames(1);
		CHECK(settings.Quality == ViewportQuality::Project);
		CHECK(UI::ItemProbe::Find("Viewport.Quality")->Text == "Custom");

		// "Graphics Quality..." opens Project Settings at its page.
		REQUIRE(editor.Click("Viewport.Quality"));
		REQUIRE(editor.Click("Viewport.Quality.Open"));
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("ProjectSettings.Renderer.Quality.Row.ShadowResolution").has_value(); }));
		CHECK(editor.Layer->GetPanels().IsOpen(EditorPanels::c_ProjectSettings));
	}

	TEST_CASE("The viewport's debug view chip lights while a debug view colors the image")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIDebugView"));
		editor.Frames(2);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		REQUIRE(UI::ItemProbe::Find("Viewport.DebugView").has_value());
		const ImU32 off = UI::ItemProbe::Find("Viewport.DebugView")->Color;
		CHECK(off != ToColor(colors.Accent));
		// Named after what the image shows, as in its menu.
		CHECK(UI::ItemProbe::Find("Viewport.DebugView")->Text == "Lit");

		editor.Run("viewport.setSettings", { { "debugView", "lod" } });
		editor.Frames(1);
		CHECK(UI::ItemProbe::Find("Viewport.DebugView")->Color == ToColor(colors.Accent));
		CHECK(UI::ItemProbe::Find("Viewport.DebugView")->Text == "LOD");

		// The streaming view colors loading and failed assets as the Streaming panel does: a warning and an error.
		const ViewportDebugColors& debugColors = editor.Context().GetViewport().GetToolSettings().DebugColors;
		CHECK(ToColor(ImVec4(debugColors.Pending.r, debugColors.Pending.g, debugColors.Pending.b, 1.0f)) == ToColor(GetAssetStateColor(AssetState::Loading)));
		CHECK(ToColor(ImVec4(debugColors.Failed.r, debugColors.Failed.g, debugColors.Failed.b, 1.0f)) == ToColor(GetAssetStateColor(AssetState::Failed)));
		CHECK(ToColor(ImVec4(debugColors.Pending.r, debugColors.Pending.g, debugColors.Pending.b, 1.0f)) == ToColor(colors.Warning));
		CHECK(ToColor(ImVec4(debugColors.Failed.r, debugColors.Failed.g, debugColors.Failed.b, 1.0f)) == ToColor(colors.Error));
		CHECK(ToColor(ImVec4(debugColors.LOD[0].r, debugColors.LOD[0].g, debugColors.LOD[0].b, 1.0f)) == ToColor(colors.Success));
		// The mip view tells the levels textures lack apart with the same meanings: as needed is a success, 3 or more an error.
		CHECK(ToColor(ImVec4(debugColors.Mip[0].r, debugColors.Mip[0].g, debugColors.Mip[0].b, 1.0f)) == ToColor(colors.Success));
		CHECK(ToColor(ImVec4(debugColors.Mip[1].r, debugColors.Mip[1].g, debugColors.Mip[1].b, 1.0f)) == ToColor(colors.Info));
		CHECK(ToColor(ImVec4(debugColors.Mip[2].r, debugColors.Mip[2].g, debugColors.Mip[2].b, 1.0f)) == ToColor(colors.Warning));
		CHECK(ToColor(ImVec4(debugColors.Mip[3].r, debugColors.Mip[3].g, debugColors.Mip[3].b, 1.0f)) == ToColor(colors.Error));
		editor.Run("viewport.setSettings", { { "debugView", "mip" } });
		editor.Frames(1);
		CHECK(UI::ItemProbe::Find("Viewport.DebugView")->Text == "Mip");
		CHECK(ImGuiHarness::CountFallbackGlyphs(editor.FindPanelWindow(EditorPanels::c_Viewport)) == 0);

		// The lighting views, named as in the menu; their marks are a note (Azurite: too dark) and an error (Cinnabar: too
		// bright), the luminance bands ramp from the chrome's dark to the text's light, and empty pixels are the disabled text's.
		const std::pair<const char*, const char*> lightingViews[] = { { "lighting", "Lighting" }, { "ao", "AO" }, { "indirect", "Indirect" },
			{ "luminance", "Luminance" }, { "albedo", "Albedo" }, { "voxels", "Voxels" }, { "gi", "GI" }, { "open", "Open" }, { "probes", "Probes" } };
		for (const auto& [view, label] : lightingViews)
		{
			CAPTURE(view);
			editor.Run("viewport.setSettings", { { "debugView", view } });
			editor.Frames(1);
			CHECK(UI::ItemProbe::Find("Viewport.DebugView")->Text == label);
			CHECK(UI::ItemProbe::Find("Viewport.DebugView")->Color == ToColor(colors.Accent));
		}
		const LightingViewColors& lighting = debugColors.Lighting;
		const auto opaque = [](const glm::vec4& color) { return ToColor(ImVec4(color.r, color.g, color.b, 1.0f)); };
		const auto token = [](const ImVec4& color) { return ToColor(ImVec4(color.x, color.y, color.z, 1.0f)); };
		CHECK(opaque(lighting.AlbedoLow) == token(colors.Info));
		CHECK(opaque(lighting.AlbedoHigh) == token(colors.Error));
		CHECK(opaque(lighting.Background) == token(colors.TextDisabled));
		CHECK(opaque(lighting.TwoSided) == token(colors.Error));
		CHECK(opaque(lighting.Luminance.front()) == token(colors.Chrome));
		CHECK(opaque(lighting.Luminance.back()) == token(colors.Text));
		CHECK(ImGuiHarness::CountFallbackGlyphs(editor.FindPanelWindow(EditorPanels::c_Viewport)) == 0);
		editor.Run("viewport.setSettings", { { "debugView", "mip" } });
		editor.Frames(1);

		// Clicking the chip offers the views instead of toggling.
		REQUIRE(editor.Click("Viewport.DebugView"));
		CHECK(editor.Context().GetViewport().GetSettings().DebugView == ViewportDebugView::Mip);

		// The path-traced view, and the entry that flips it to the normal picture, which waits for it.
		REQUIRE(UI::ItemProbe::Find("Viewport.DebugView.Flip").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.DebugView.Flip")->Enabled);
		REQUIRE(editor.Click("Viewport.DebugView.PathTraced"));
		editor.Frames(1);
		const SceneView& view = editor.Context().GetViewport().GetActiveView();
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK(UI::ItemProbe::Find("Viewport.DebugView")->Text == "Path Traced");
		REQUIRE(editor.Click("Viewport.DebugView"));
		REQUIRE(editor.Click("Viewport.DebugView.Flip"));
		CHECK(view.ShowsNormalPicture());
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		// F9 over the view flips it back, and opens the view from any other.
		editor.Frames(1);
		const std::optional<UI::ItemProbe::Item> image = UI::ItemProbe::Find("Viewport.Image");
		REQUIRE(image);
		editor.Harness.MoveMouse(ImVec2((image->Min.x + image->Max.x) * 0.5f, (image->Min.y + image->Max.y) * 0.5f));
		editor.Frames(2);
		const auto tap = [&editor]()
		{
			editor.Harness.SetKey(ImGuiKey_F9, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_F9, false);
			editor.Frames(1);
		};
		tap();
		CHECK_FALSE(view.ShowsNormalPicture());
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		editor.Run("viewport.setSettings", { { "debugView", "none" } });
		tap();
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK_FALSE(view.ShowsNormalPicture());
	}

	TEST_CASE("Simulate, Pause and Step on the toolbar")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor({}, WithFeatureProject("EditorUISimulate"));
		editor.Frames(2);
		CHECK_FALSE(editor.Click("Toolbar.Step")); // Only while paused

		REQUIRE(editor.Click("Toolbar.Simulate"));
		CHECK(editor.Context().GetSceneState() == SceneState::Simulate);
		editor.Frames(1);
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.Simulate")->Enabled);
		REQUIRE(editor.Click("Toolbar.Pause"));
		REQUIRE(editor.Context().IsPaused());
		editor.Frames(1);
		REQUIRE(editor.Click("Toolbar.Step"));
		CHECK(editor.Context().GetActiveScene()->GetStepFrames() == 1);
		editor.Frames(1);
		CHECK(editor.Context().GetActiveScene()->GetStepFrames() == 0);
		REQUIRE(editor.Click("Toolbar.Pause"));
		CHECK_FALSE(editor.Context().IsPaused());
		REQUIRE(editor.Click("Toolbar.Stop"));
		CHECK(editor.Context().GetSceneState() == SceneState::Edit);
	}

	TEST_CASE("The Game view is a tab beside the Scene view, and Play brings it forward and gives the game the keyboard")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIGameView"));
		editor.Frames(2);
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		REQUIRE(panels.FindDescriptor(EditorPanels::c_Game));
		CHECK(panels.FindDescriptor(EditorPanels::c_Viewport)->Title == "Scene");
		ImGuiWindow* sceneWindow = editor.FindPanelWindow(EditorPanels::c_Viewport);
		ImGuiWindow* gameWindow = editor.FindPanelWindow(EditorPanels::c_Game);
		REQUIRE(sceneWindow);
		REQUIRE(gameWindow);
		REQUIRE(sceneWindow->DockNode);
		CHECK(gameWindow->DockNode == sceneWindow->DockNode);
		const GameViewPanel* game = panels.Get<GameViewPanel>(EditorPanels::c_Game);
		const ViewportPanel* scene = panels.Get<ViewportPanel>(EditorPanels::c_Viewport);
		REQUIRE(game);
		REQUIRE(scene);
		// The Scene view in front; the Game view renders nothing behind it.
		CHECK_FALSE(game->IsShown());
		CHECK(UI::ItemProbe::Find("Viewport.Image").has_value());
		CHECK(editor.Context().GetViewport().GetGameViewSize() == glm::uvec2(0));
		CHECK_FALSE(editor.Context().IsGameInputActive());

		// Play brings it forward with the keyboard: the game has the input at once.
		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(3);
		REQUIRE(editor.Context().IsPlaying());
		CHECK(game->IsShown());
		CHECK(editor.Context().IsGameInputActive());
		CHECK(Input::IsEnabled());
		const glm::uvec2 gameSize = editor.Context().GetViewport().GetGameViewSize();
		CHECK(gameSize == game->GetRenderSize());
		CHECK(gameSize.x > 0);

		// Shift+F1 leaves it: the game loses the input, the view stays.
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Harness.SetKey(ImGuiKey_F1, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F1, false);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(2);
		CHECK_FALSE(editor.Context().IsGameInputActive());
		CHECK_FALSE(Input::IsEnabled());
		CHECK(game->IsShown());
		// A click in the image hands it back; the toolbar's chips never do.
		REQUIRE(editor.Click("GameView.Stats"));
		CHECK_FALSE(editor.Context().IsGameInputActive());
		REQUIRE(editor.Click("GameView.Stats"));
		const ViewportImageArea& image = game->GetImageArea();
		editor.ClickAt(ImVec2(image.Min.x + image.Size.x * 0.5f, image.Min.y + image.Size.y * 0.5f));
		editor.Frames(1);
		CHECK(editor.Context().IsGameInputActive());
		// A player holding a game key on Ctrl (crouching) still leaves with Shift+F1.
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Harness.SetKey(ImGuiKey_F1, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F1, false);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(2);
		CHECK_FALSE(editor.Context().IsGameInputActive());
		editor.ClickAt(ImVec2(image.Min.x + image.Size.x * 0.5f, image.Min.y + image.Size.y * 0.5f));
		editor.Frames(1);
		CHECK(editor.Context().IsGameInputActive());

		// Stop brings the Scene view back, and the game's input goes.
		REQUIRE(editor.Click("Toolbar.Stop"));
		editor.Frames(3);
		CHECK_FALSE(editor.Context().IsPlaying());
		CHECK_FALSE(game->IsShown());
		CHECK(UI::ItemProbe::Find("Viewport.Image").has_value());
		CHECK_FALSE(editor.Context().IsGameInputActive());

		// The Game view shown while editing shows the edited scene's camera; it hands no input to a game that does not run.
		panels.Focus(EditorPanels::c_Game);
		editor.Frames(3);
		CHECK(game->IsShown());
		CHECK_FALSE(editor.Context().IsGameInputActive());
		CHECK_FALSE(UI::ItemProbe::Find("GameView.NoCamera").has_value());
		// editor.showPanel names it, and the Scene view by its old id or its title.
		editor.Run("editor.showPanel", { { "panel", "Scene" } });
		editor.Frames(3);
		CHECK_FALSE(game->IsShown());
		editor.Run("editor.showPanel", { { "panel", "Game" } });
		editor.Frames(3);
		CHECK(game->IsShown());
	}

	TEST_CASE("While another program has the focus the playing Game view keeps the input but the game reads no devices")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIGameViewFocus"));
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(3);
		REQUIRE(editor.Context().IsPlaying());
		CHECK(editor.Context().IsGameInputActive());
		CHECK(Input::IsEnabled());

		// The person switches to the IDE: the application reads the window's focus every frame (Input::SetWindowFocused; the
		// harness runs no application frames, so the test does it, and begins input frames as Application does). The Game
		// view keeps ImGui's focus and the input, so the edit shortcuts stay off, and a gamepad touched there reads at rest.
		editor.Host->WindowFocused = false;
		Input::SetWindowFocused(false);
		editor.Frames(2);
		CHECK(editor.Context().IsGameInputActive());
		CHECK_FALSE(editor.Context().AcceptsEditShortcuts());
		CHECK(Input::IsEnabled());
		float axes[c_GamepadAxisCount] = {};
		axes[static_cast<size_t>(GamepadAxis::LeftX)] = 1.0f;
		bool buttons[c_GamepadButtonCount] = {};
		buttons[static_cast<size_t>(GamepadButton::A)] = true;
		Input::BeginFrame();
		Input::ProcessGamepad(0, true, axes, buttons);
		editor.Frames(2);
		Input::BeginFrame();
		CHECK_FALSE(Input::IsGamepadButtonDown(0, GamepadButton::A));
		CHECK(Input::GetGamepadAxis(0, GamepadAxis::LeftX) == 0.0f);

		// Back in the editor a frame later, without a click: the game reads the devices again, and the pad still held presses
		// nothing.
		Input::BeginFrame();
		editor.Host->WindowFocused = true;
		Input::SetWindowFocused(true);
		editor.Frames(2);
		CHECK(editor.Context().IsGameInputActive());
		CHECK_FALSE(Input::IsGamepadButtonDown(0, GamepadButton::A));
		CHECK(Input::GetGamepadAxis(0, GamepadAxis::LeftX) == 0.0f);
		// Let go and press again: that press is the game's.
		Input::BeginFrame();
		Input::ProcessGamepad(0, true, nullptr, nullptr);
		editor.Frames(1);
		Input::BeginFrame();
		Input::ProcessGamepad(0, true, axes, buttons);
		CHECK(Input::IsGamepadButtonDown(0, GamepadButton::A));
		CHECK(Input::GetGamepadAxis(0, GamepadAxis::LeftX) == doctest::Approx(1.0f));
		Input::ProcessGamepad(0, false, nullptr, nullptr);

		REQUIRE(editor.Click("Toolbar.Stop"));
		editor.Frames(3);
		CHECK_FALSE(editor.Context().IsGameInputActive());
	}

	TEST_CASE("The click that gives the playing Game view the focus reaches the game, and a button held before it does not")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIGameViewClick"));
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(3);
		REQUIRE(editor.Context().IsPlaying());
		// Another panel has the focus: the game has no input, and the person holds the right mouse button meanwhile.
		editor.Layer->GetPanels().Focus(EditorPanels::c_Hierarchy);
		editor.Frames(2);
		REQUIRE_FALSE(editor.Context().IsGameInputActive());
		REQUIRE_FALSE(Input::IsEnabled());
		Input::BeginFrame();
		Input::ProcessMouseButton(Mouse::ButtonRight, true);
		const std::optional<UI::ItemProbe::Item> image = UI::ItemProbe::Find("GameView.Image");
		REQUIRE(image.has_value());
		editor.Harness.MoveMouse(image->GetCenter());
		editor.Frames(1);

		// The left click into the image, which the device reports in the same input frame as ImGui gets it (as GLFW's events
		// reach both). ImGui gives the view the focus as that frame ends, so the game gets the input in the next one: the
		// click, pressed in the frame before, is still the game's (it reads as held).
		Input::BeginFrame();
		Input::ProcessMouseButton(Mouse::ButtonLeft, true);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		Input::BeginFrame();
		editor.Frames(1);
		CHECK(editor.Context().IsGameInputActive());
		CHECK(Input::IsEnabled());
		CHECK(Input::IsMouseButtonDown(Mouse::ButtonLeft));
		CHECK_FALSE(Input::IsMouseButtonDown(Mouse::ButtonRight));
		Input::BeginFrame();
		Input::ProcessMouseButton(Mouse::ButtonLeft, false);
		Input::ProcessMouseButton(Mouse::ButtonRight, false);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(1);
		CHECK(Input::IsMouseButtonReleased(Mouse::ButtonLeft));
		CHECK_FALSE(Input::IsMouseButtonReleased(Mouse::ButtonRight));

		REQUIRE(editor.Click("Toolbar.Stop"));
		editor.Frames(3);
	}

	TEST_CASE("The Game view letterboxes aspect ratios and scales fixed resolutions to fit")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIGameViewSizes"));
		editor.Frames(2);
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		panels.Focus(EditorPanels::c_Game);
		editor.Frames(3);
		const GameViewPanel* game = panels.Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(game);
		REQUIRE(game->IsShown());
		const auto area = [&]()
		{
			// The image's area: what the panel shows under its toolbar (the image fills it in the free mode).
			editor.Run("viewport.setSettings", { { "gameView", { { "mode", "free" } } } });
			editor.Frames(2);
			return game->GetImageArea();
		};
		const ViewportImageArea free = area();
		CHECK(game->GetRenderSize() == free.GetPixelSize());
		const auto checkAspect = [&](const char* mode, float aspect)
		{
			CAPTURE(mode);
			editor.Run("viewport.setSettings", { { "gameView", { { "mode", mode } } } });
			editor.Frames(2);
			const ViewportImageArea& image = game->GetImageArea();
			const glm::uvec2 pixels = game->GetRenderSize();
			// The rendered image keeps the aspect ratio within a pixel...
			CHECK(std::abs(static_cast<float>(pixels.x) / aspect - static_cast<float>(pixels.y)) <= 1.0f);
			// ...and so does what shows, the largest such rectangle inside the area, centered with bars on two sides.
			CHECK(std::abs(image.Size.x / aspect - image.Size.y) <= 1.0f);
			const bool fillsWidth = std::abs(image.Size.x - free.Size.x) <= 1.0f;
			const bool fillsHeight = std::abs(image.Size.y - free.Size.y) <= 1.0f;
			CHECK(fillsWidth != fillsHeight);
			CHECK(image.Min.x >= free.Min.x - 0.5f);
			CHECK(image.Min.y >= free.Min.y - 0.5f);
			CHECK(image.Min.x + image.Size.x <= free.Min.x + free.Size.x + 0.5f);
			CHECK(image.Min.y + image.Size.y <= free.Min.y + free.Size.y + 0.5f);
		};
		checkAspect("16:9", 16.0f / 9.0f);
		checkAspect("4:3", 4.0f / 3.0f);
		checkAspect("21:9", 21.0f / 9.0f);
		// A fixed resolution renders at exactly its pixels, shown scaled to fit.
		editor.Run("viewport.setSettings", { { "gameView", { { "mode", "1920x1080" } } } });
		editor.Frames(2);
		CHECK(game->GetRenderSize() == glm::uvec2(1920, 1080));
		CHECK(std::abs(game->GetImageArea().Size.x / (16.0f / 9.0f) - game->GetImageArea().Size.y) <= 1.0f);
		editor.Run("viewport.setSettings", { { "gameView", { { "mode", "custom" }, { "width", 640 }, { "height", 480 } } } });
		editor.Frames(2);
		CHECK(game->GetRenderSize() == glm::uvec2(640, 480));
		CHECK(editor.Run("viewport.getSettings")["gameView"] == nlohmann::json { { "mode", "custom" }, { "width", 640 }, { "height", 480 } });
		// The resolution menu shows the mode and switches it.
		CHECK(UI::ItemProbe::Find("GameView.Resolution")->Text == "640 x 480");
	}

	TEST_CASE("While the game plays, the Game view gives it its screen at the rendered resolution, focused or not")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIGameViewScreen"));
		editor.Frames(2);
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		const GameViewPanel* game = panels.Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(game);
		editor.Run("viewport.setSettings", { { "gameView", { { "mode", "1920x1080" } } } });
		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(3);
		REQUIRE(editor.Context().IsPlaying());
		REQUIRE(game->IsShown());
		REQUIRE(editor.Context().IsGameInputActive());
		CHECK(Input::GetViewportSize() == glm::vec2(1920.0f, 1080.0f));

		// Another panel takes the keyboard; the Game view still shows the game, and its screen follows a new resolution.
		panels.Focus(EditorPanels::c_Hierarchy);
		editor.Frames(2);
		REQUIRE(game->IsShown());
		REQUIRE_FALSE(editor.Context().IsGameInputActive());
		editor.Run("viewport.setSettings", { { "gameView", { { "mode", "custom" }, { "width", 640 }, { "height", 480 } } } });
		editor.Frames(2);
		CHECK(game->GetRenderSize() == glm::uvec2(640, 480));
		CHECK(Input::GetViewportSize() == glm::vec2(640.0f, 480.0f));
		// The game's window is that screen.
		CHECK(editor.Context().GetGameWindow().GetState().Width == 640);
		CHECK(editor.Context().GetGameWindow().GetState().Height == 480);
		editor.Run("play.stop");
	}

	TEST_CASE("The game's UI is laid out, drawn and hit at the Game view's resolution, whatever the panel's size")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIGameViewUI"));
		editor.Frames(2);
		const GameViewPanel* game = editor.Layer->GetPanels().Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(game);
		editor.Run("viewport.setSettings", { { "gameView", { { "mode", "1280x720" } } } });
		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(3);
		REQUIRE(editor.Context().IsPlaying());
		REQUIRE(game->IsShown());
		REQUIRE(game->GetRenderSize() == glm::uvec2(1280, 720));
		// Shown smaller than it renders.
		REQUIRE(game->GetImageArea().Size.x < 1280.0f);

		// The UI's input screen is the rendered image, which the UI pass lays out for too (GameUIRenderer: the frame's size at
		// the game window's content scale): what is hit is what is drawn. Input positions are in its pixels.
		const UIInputScreen input = GameUIScene::GetInputScreen();
		CHECK(input.Screen.Size == glm::vec2(1280.0f, 720.0f));
		CHECK(input.Screen.ContentScale == editor.Context().GetGameWindow().GetState().ContentScale);
		CHECK(input.InputToPixels == glm::vec2(1.0f));
		// So the feature menu lays out as at 1280 x 720 on any panel (FeatureCommands checks the same rect), and a click at its
		// Play Button's center lands on it.
		const nlohmann::json layout = editor.Run("ui.layout", { { "entity", "F7E0000000000072" } });
		CHECK(layout["elements"][0]["rect"] == nlohmann::json { 952, 40, 288, 48 });
		const nlohmann::json clicked = editor.Run("input.click", { { "entity", "F7E0000000000072" }, { "wait", false } });
		CHECK(clicked["position"] == nlohmann::json { 1096, 64 });
		// The harness runs no input frames of its own: the click is pressed and let go in frames run as the application runs
		// them, and the press focuses the button the UI system hits at that position.
		for (int frame = 0; frame < 4; frame++)
		{
			Input::BeginFrame();
			editor.Frames(1);
		}
		CHECK(Input::GetMousePosition() == glm::vec2(1096.0f, 64.0f));
		CHECK(editor.Run("ui.layout", { { "entity", "F7E0000000000072" } })["elements"][0]["focused"] == true);
		editor.Run("play.stop");
	}

	TEST_CASE("The Scene view keeps the editor camera while playing, and the Game camera toggle (F8) looks through the scene's")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorUIGameCamera"));
		// The toolbar's chips settle in the frame after the panel took its docked width (at this width the last ones show as
		// icons), so that the click lands on the chip as drawn.
		editor.Frames(3);
		const ViewportPanel* scene = editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
		REQUIRE(scene);
		ViewportSettings& settings = editor.Context().GetViewport().GetSettings();
		CHECK_FALSE(scene->IsPiloting());
		// The toolbar's chips settle a frame after the layout gives the view its width (the last ones become icons in a view
		// narrowed by the side panels): the click goes where the chip stays.
		bool settled = false;
		for (int frame = 0; frame < 10 && !settled; frame++)
		{
			const std::optional<UI::ItemProbe::Item> before = UI::ItemProbe::Find("Viewport.GameCamera");
			editor.Frames(1);
			const std::optional<UI::ItemProbe::Item> after = UI::ItemProbe::Find("Viewport.GameCamera");
			settled = before && after && before->Min.x == after->Min.x && before->Max.x == after->Max.x && before->Min.y == after->Min.y;
		}
		REQUIRE(settled);
		REQUIRE(editor.Click("Viewport.GameCamera"));
		editor.Frames(1);
		CHECK(settings.PilotGameCamera);
		CHECK(scene->IsPiloting());
		// F8 with the Scene view under the mouse toggles it back.
		const ViewportImageArea& image = scene->GetImageArea();
		editor.Harness.MoveMouse(ImVec2(image.Min.x + image.Size.x * 0.5f, image.Min.y + image.Size.y * 0.5f));
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F8, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F8, false);
		editor.Frames(1);
		CHECK_FALSE(settings.PilotGameCamera);
		CHECK_FALSE(scene->IsPiloting());

		// Playing, the Scene view stays an editor view of the running scene: all its chips, the editor camera.
		editor.Run("play.start", { { "build", false } });
		editor.Frames(2);
		REQUIRE(editor.Context().IsPlaying());
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		editor.Frames(3);
		for (const char* chip : { "Viewport.Camera", "Viewport.Grid", "Viewport.Gizmos", "Viewport.PreviewLighting", "Viewport.GameUI", "Viewport.GameCamera" })
		{
			CAPTURE(chip);
			CHECK(UI::ItemProbe::Find(chip).has_value());
		}
		CHECK_FALSE(scene->IsPiloting());
		CHECK_FALSE(editor.Context().IsGameInputActive());
		editor.Run("play.stop");
	}

	TEST_CASE("A cursor the game locks stays in the game view, which says how to free it; Shift+F1 and stopping free it")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor({}, WithFeatureProject("EditorUICursorLock"));
		editor.Run("script.load", { { "path", FileSystem::ToUTF8(GetTestScriptModule(STRATA_TEST_SCRIPTS_API)) } });
		const nlohmann::json created = editor.Run("entity.create", { { "name", "Mouse Look" } });
		editor.Run("script.add", { { "entity", created["id"] }, { "class", "CursorProbe" } });
		editor.Frames(2);
		const GameViewPanel* viewport = editor.Layer->GetPanels().Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(viewport);
		const ImGuiIO& io = ImGui::GetIO();

		// Playing (started by the command: the Game view does not come forward), the game asked for a locked cursor; until
		// the Game view has the input the editor keeps the mouse.
		editor.Run("play.start", { { "build", false } });
		editor.Layer->GetPanels().ShowTab(EditorPanels::c_Game);
		editor.Frames(2);
		REQUIRE(editor.Context().IsPlaying());
		REQUIRE(viewport->IsShown());
		CHECK(Input::GetGameCursorMode() == CursorMode::Locked);
		CHECK(Input::GetCursorMode() == CursorMode::Normal);
		CHECK((io.ConfigFlags & ImGuiConfigFlags_NoMouse) == 0);
		CHECK(viewport->GetShownMouseHint().empty());

		// Clicking the game gives it the input: the cursor locks, the editor's UI ignores the mouse, and the view says how to
		// get it back.
		const ViewportImageArea& image = viewport->GetImageArea();
		const ImVec2 center(image.Min.x + image.Size.x * 0.5f, image.Min.y + image.Size.y * 0.5f);
		editor.ClickAt(center);
		editor.Frames(1);
		REQUIRE(editor.Context().IsGameInputActive());
		CHECK(Input::GetCursorMode() == CursorMode::Locked);
		CHECK((io.ConfigFlags & ImGuiConfigFlags_NoMouse) != 0);
		CHECK(viewport->GetShownMouseHint() == "Shift+F1 frees the mouse \xC2\xB7 Ctrl+P stops the game");
		// With Blender's keys another one plays and stops.
		REQUIRE(editor.Context().GetKeymap().SetPreset(EditorKeymap::c_BlenderPreset));
		editor.Frames(1);
		CHECK(viewport->GetShownMouseHint() == "Shift+F1 frees the mouse \xC2\xB7 F5 stops the game");
		// Without a key of its own Play has nothing to name.
		REQUIRE(editor.Context().GetKeymap().Unbind(KeymapActions::c_Play, EditorKeymap::c_BlenderPreset));
		editor.Frames(1);
		CHECK(viewport->GetShownMouseHint() == "Shift+F1 frees the mouse");
		REQUIRE(editor.Context().GetKeymap().SetPreset(EditorKeymap::c_StrataPreset));

		// Shift+F1 leaves the game view: the cursor and the mouse are the editor's again, and the hint goes.
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Harness.SetKey(ImGuiKey_F1, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F1, false);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(2);
		CHECK_FALSE(editor.Context().IsGameInputActive());
		CHECK(Input::GetCursorMode() == CursorMode::Normal);
		CHECK((io.ConfigFlags & ImGuiConfigFlags_NoMouse) == 0);
		CHECK(viewport->GetShownMouseHint().empty());

		// Clicking back locks it again, with the hint, which goes after a few seconds while the cursor stays locked.
		editor.ClickAt(center);
		editor.Frames(1);
		CHECK(Input::GetCursorMode() == CursorMode::Locked);
		CHECK((io.ConfigFlags & ImGuiConfigFlags_NoMouse) != 0);
		CHECK_FALSE(viewport->GetShownMouseHint().empty());
		editor.Frames(static_cast<int>(GameViewPanel::c_MouseHintSeconds) + 1, 1.0f);
		CHECK(viewport->GetShownMouseHint().empty());
		CHECK((io.ConfigFlags & ImGuiConfigFlags_NoMouse) != 0);

		// Stopping (Ctrl+P, here the command) gives everything back.
		editor.Run("play.stop");
		editor.Frames(2);
		CHECK(Input::GetGameCursorMode() == CursorMode::Normal);
		CHECK(Input::GetCursorMode() == CursorMode::Normal);
		CHECK((io.ConfigFlags & ImGuiConfigFlags_NoMouse) == 0);
		CHECK(viewport->GetShownMouseHint().empty());
	}

	TEST_CASE("Opening another project while the game plays shows its scene, not the Game view Play had brought forward")
	{
		HarnessEditor editor({}, WithFeatureProject("EditorUIPlayThenOpen"));
		editor.Frames(2);
		const GameViewPanel* game = editor.Layer->GetPanels().Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(game);
		CHECK_FALSE(game->IsShown());
		REQUIRE(editor.Click("Toolbar.Play"));
		REQUIRE(editor.FramesUntil([game]() { return game->IsShown(); }));
		editor.RunToCompletion("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("EditorUIPlayThenOpen") / "Next") }, { "name", "Next" },
			{ "template", "basic3d" }, { "force", true } });
		editor.Frames(3);
		CHECK_FALSE(editor.Context().IsPlaying());
		CHECK_FALSE(game->IsShown());
		CHECK(UI::ItemProbe::Find("Viewport.Image").has_value());
	}

	TEST_CASE("The View menu's Path Traced Picture is ticked while the view shows it, and unticked leaves the view for good")
	{
		HarnessEditor editor({}, WithFeatureProject("EditorUIPathTracedMenu"));
		editor.Frames(2);
		const auto choose = [&editor]()
		{
			REQUIRE(editor.Click("Menu.View"));
			editor.Frames(1);
			REQUIRE(editor.Click("Menu.View.PathTraced"));
			editor.Frames(2);
		};
		const SceneView& view = editor.Context().GetViewport().GetActiveView();
		choose();
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK_FALSE(view.ShowsNormalPicture());
		choose();
		CHECK(view.GetSettings().DebugView == ViewportDebugView::None);
		CHECK_FALSE(view.ShowsNormalPicture());
		// F9's flip shows the normal picture meanwhile: the entry is unticked, and brings the path-traced one back.
		choose();
		editor.Harness.SetKey(ImGuiKey_F9, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F9, false);
		editor.Frames(2);
		REQUIRE(view.ShowsNormalPicture());
		choose();
		CHECK_FALSE(view.ShowsNormalPicture());
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
	}

	TEST_CASE("The game view says what the game asked of its window, which play mode does not apply")
	{
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		HarnessEditor editor({}, WithFeatureProject("EditorUIGameWindow"));
		editor.Run("script.load", { { "path", FileSystem::ToUTF8(GetTestScriptModule(STRATA_TEST_SCRIPTS_API)) } });
		const nlohmann::json created = editor.Run("entity.create", { { "name", "Display Options" } });
		editor.Run("script.add", { { "entity", created["id"] }, { "class", "WindowRequests" }, { "fields", { { "Mode", 1 }, { "Width", 1920 }, { "Height", 1080 } } } });
		editor.Frames(2);
		const GameViewPanel* viewport = editor.Layer->GetPanels().Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(viewport);
		CHECK(viewport->GetShownGameWindowNotice().empty());

		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(3);
		REQUIRE(editor.Context().IsPlaying());
		REQUIRE(viewport->IsShown());
		// The requests reach the editor's game window service only (EditorHost offers no way to change the editor's window).
		CHECK(viewport->GetShownGameWindowNotice() == "The game asked for fullscreen at 1920 x 1080 pixels with vsync off; play mode keeps the editor's window.");
		CHECK(editor.Run("editor.status", { { "sections", { "game" } } })["game"]["windowRequests"]["mode"] == "fullscreen");
		// The "Game's request" mode renders at the resolution the game asked for.
		editor.Run("viewport.setSettings", { { "gameView", { { "mode", "game" } } } });
		editor.Frames(2);
		CHECK(viewport->GetRenderSize() == glm::uvec2(1920, 1080));
		CHECK(UI::ItemProbe::Find("GameView.Resolution")->Text == "Game's 1920 x 1080");
		// It lies over the game's own UI: read once, it goes.
		REQUIRE(editor.FramesUntil([&]() { return viewport->GetShownGameWindowNotice().empty(); }, std::chrono::seconds(60)));
		CHECK(editor.Context().IsPlaying());

		REQUIRE(editor.Click("Toolbar.Stop"));
		editor.Frames(1);
		CHECK(viewport->GetShownGameWindowNotice().empty());
	}

	TEST_CASE("Gizmo drags snap per the toolbar's snap toggle, inverted while Ctrl is held")
	{
		HarnessEditor editor({}, WithFeatureProject("EditorUISnap"));
		editor.Frames(2);
		// An entity where the editor camera looks: at the center of the image, under the gizmo's center handle (which
		// moves it in the view's plane).
		const glm::vec3 target = editor.Context().GetViewport().GetCamera().GetTarget();
		const nlohmann::json created = editor.Run("entity.create", { { "name", "SnapTarget" },
			{ "components", { { "Transform", { { "Translation", { target.x, target.y, target.z } } } } } } });
		const std::optional<UUID> id = UUIDFromJson(created["id"]);
		REQUIRE(id);
		editor.Run("selection.set", { { "entities", { created["id"] } } });
		editor.Frames(2);
		const ViewportPanel* viewport = editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
		REQUIRE(viewport);
		const ViewportImageArea& image = viewport->GetImageArea();
		const ImVec2 center(image.Min.x + image.Size.x * 0.5f, image.Min.y + image.Size.y * 0.5f);
		ViewportToolSettings& toolSettings = editor.Context().GetViewport().GetToolSettings();
		REQUIRE(toolSettings.Gizmo == GizmoOperation::Translate);
		const float step = toolSettings.TranslateSnap;

		// Drags the center handle across a good part of the image (with Ctrl held or not) and returns how far the entity
		// went; the drag is undone afterwards, so the entity is back under the image's center.
		const auto drag = [&](bool ctrl)
		{
			Entity entity = editor.Context().GetActiveScene()->GetEntityByUUID(*id);
			REQUIRE(entity);
			const glm::vec3 before = entity.GetComponent<TransformComponent>().Translation;
			// Hover first, over a few frames: the viewport hands the mouse to the gizmo once it knows the gizmo is under it,
			// and ImGui applies a mouse move queued with a key change a frame later.
			editor.Harness.MoveMouse(center);
			editor.Frames(1);
			if (ctrl)
				editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			editor.Frames(3);
			REQUIRE(ImGuizmo::IsOver());
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
			REQUIRE(ImGuizmo::IsUsingAny());
			editor.Harness.MoveMouse(ImVec2(center.x + image.Size.x * 0.1f, center.y + image.Size.y * 0.05f));
			editor.Frames(1);
			editor.Harness.MoveMouse(ImVec2(center.x + image.Size.x * 0.2f, center.y + image.Size.y * 0.1f));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(1);
			if (ctrl)
				editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			editor.Frames(1);
			const glm::vec3 moved = entity.GetComponent<TransformComponent>().Translation - before;
			// The drag was one undo step.
			REQUIRE(editor.Context().Undo());
			editor.Frames(1);
			CHECK(entity.GetComponent<TransformComponent>().Translation == before);
			return moved;
		};
		// Whether every axis moved by whole snapping steps.
		const auto snapped = [step](const glm::vec3& moved)
		{
			for (int axis = 0; axis < 3; axis++)
			{
				const float steps = moved[axis] / step;
				if (std::abs(steps - std::round(steps)) > 0.01f)
					return false;
			}
			return true;
		};

		// Snapping off: free drags; Ctrl snaps.
		glm::vec3 moved = drag(false);
		CHECK(glm::length(moved) > step);
		CHECK_FALSE(snapped(moved));
		moved = drag(true);
		CHECK(glm::length(moved) > step);
		CHECK(snapped(moved));
		// Snapping on: snapped drags; Ctrl frees them.
		REQUIRE(editor.Click("Toolbar.Snap"));
		REQUIRE(toolSettings.Snap);
		moved = drag(false);
		CHECK(glm::length(moved) > step);
		CHECK(snapped(moved));
		moved = drag(true);
		CHECK(glm::length(moved) > step);
		CHECK_FALSE(snapped(moved));
	}

	TEST_CASE("A selected row keeps the accent under the mouse, other rows hover in a neutral color")
	{
		ImGuiHarness harness;
		ImVec2 rowMin[2];
		ImVec2 rowMax[2];
		const auto draw = [&]()
		{
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 20.0f, ImGui::GetFontSize() * 10.0f));
			ImGui::Begin("Rows");
			for (int row = 0; row < 2; row++)
			{
				const bool selected = row == 0;
				UI::PushSelectionColors(selected);
				ImGui::Selectable(selected ? "Selected" : "Other", selected);
				UI::PopSelectionColors();
				// Selectables draw their background into half the item spacing around them.
				const ImVec2 spacing = ImGui::GetStyle().ItemSpacing;
				rowMin[row] = ImVec2(ImGui::GetItemRectMin().x - spacing.x, ImGui::GetItemRectMin().y - spacing.y);
				rowMax[row] = ImVec2(ImGui::GetItemRectMax().x + spacing.x, ImGui::GetItemRectMax().y + spacing.y);
			}
			ImGui::End();
		};
		harness.Frame(draw);
		harness.Frame(draw);
		const ImU32 selected = ImGui::GetColorU32(ImGuiCol_Header);
		const ImU32 hovered = ImGui::GetColorU32(ImGuiCol_HeaderHovered);
		const ImU32 selectedHovered = ImGui::GetColorU32(UI::GetThemeColors().SelectionHovered);
		CHECK(DrewColor(rowMin[0], rowMax[0], selected));

		const auto hover = [&](int row)
		{
			harness.MoveMouse(ImVec2((rowMin[row].x + rowMax[row].x) * 0.5f, (rowMin[row].y + rowMax[row].y) * 0.5f));
			harness.Frame(draw);
			harness.Frame(draw);
		};
		hover(0);
		CHECK(DrewColor(rowMin[0], rowMax[0], selectedHovered));
		CHECK_FALSE(DrewColor(rowMin[0], rowMax[0], hovered));
		hover(1);
		CHECK(DrewColor(rowMin[1], rowMax[1], hovered));
		CHECK_FALSE(DrewColor(rowMin[1], rowMax[1], selectedHovered));
		CHECK(DrewColor(rowMin[0], rowMax[0], selected));
	}

	TEST_CASE("A card whose title wraps puts its description below the whole title, within the height GetCardHeight gives")
	{
		// The launcher's Third-Person Adventure sample at 150%: its title took two lines and its description started on the
		// second one.
		ImGuiHarness harness({ ImVec2(1600.0f, 900.0f), 1.5f });
		const char* title = "Third-Person Adventure sample";
		const char* description = "Sky Islands: an animated robot runs, jumps and pushes a crate across floating islands";
		float width = 0.0f;
		float height = 0.0f;
		ImVec2 cardMin(0.0f, 0.0f);
		const auto draw = [&]()
		{
			ImGui::Begin("Cards");
			width = ImGui::GetFontSize() * 12.0f; // Narrower than the title, wider than its words
			height = UI::GetCardHeight(width, true, title, description);
			UI::Card("Test.WrappedCard", Icons::Box, title, description, ImVec2(width, height));
			cardMin = ImGui::GetItemRectMin();
			ImGui::End();
		};
		harness.Frame(draw);
		harness.Frame(draw);
		const std::optional<UI::ItemProbe::Item> titleRect = UI::ItemProbe::Find("Test.WrappedCard.Title");
		const std::optional<UI::ItemProbe::Item> descriptionRect = UI::ItemProbe::Find("Test.WrappedCard.Description");
		REQUIRE(titleRect.has_value());
		REQUIRE(descriptionRect.has_value());
		CHECK(titleRect->Max.y - titleRect->Min.y > ImGui::GetFontSize() * 1.5f); // The title wraps
		CHECK(descriptionRect->Min.y >= titleRect->Max.y);
		CHECK(descriptionRect->Max.y <= cardMin.y + height);
	}

	TEST_CASE("The widget kit: buttons, chips, pills, cards and dialogs")
	{
		ImGuiHarness harness;
		bool toggle = false;
		int pillClicks = 0;
		int cardClicks = 0;
		int disabledClicks = 0;
		bool modalShown = false;
		bool modalOpen = true;
		const auto draw = [&]()
		{
			ImGui::Begin("Widgets");
			UI::ToggleChip("Test.Chip", Icons::Grid3x3, "Grid", &toggle, "A toggle");
			if (UI::Pill("Test.Pill", Icons::Gauge, "16.7 ms", UI::GetThemeColors().TextSecondary, "A pill"))
				pillClicks++;
			UI::ButtonStyle disabled;
			disabled.Enabled = false;
			if (UI::ToolbarButton("Test.Disabled", Icons::Play, "Disabled", nullptr, disabled))
				disabledClicks++;
			if (UI::Card("Test.Card", Icons::Box, "Empty", "A project with nothing in it", ImVec2(ImGui::GetFontSize() * 12.0f, ImGui::GetFontSize() * 8.0f)))
				cardClicks++;
			UI::IconButton("Test.Twice", Icons::X, nullptr);
			ImGui::PushID("Other");
			UI::IconButton("Test.Twice", Icons::X, nullptr);
			ImGui::PopID();
			if (UI::SectionHeader("Test.Section", "Section"))
				UI::Heading("Heading", UI::TextSize::Display);
			ImGui::End();

			if (!modalShown)
			{
				UI::OpenModal("Test Modal");
				modalShown = true;
			}
			if (UI::BeginModal("Test Modal", "A dialog", &modalOpen))
			{
				UI::DialogButton("Test.Ok", "OK", true);
				UI::EndModal();
			}
		};
		harness.Frame(draw);
		harness.Frame(draw);

		const auto click = [&](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE(item.has_value());
			harness.MoveMouse(item->GetCenter());
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, true);
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, false);
			harness.Frame(draw);
		};
		// The modal is open first: its close button ends it.
		CHECK(UI::ItemProbe::Find("Test.Ok").has_value());
		click("Modal.Close");
		CHECK_FALSE(modalOpen);
		harness.Frame(draw);
		CHECK_FALSE(UI::ItemProbe::Find("Test.Ok").has_value());

		click("Test.Chip");
		CHECK(toggle);
		click("Test.Chip");
		CHECK_FALSE(toggle);
		click("Test.Pill");
		CHECK(pillClicks == 1);
		click("Test.Card");
		CHECK(cardClicks == 1);
		click("Test.Disabled");
		CHECK(disabledClicks == 0);
		CHECK_FALSE(UI::ItemProbe::Find("Test.Disabled")->Enabled);
		// A key that names two widgets is marked, so tests cannot click the wrong one.
		CHECK(UI::ItemProbe::Find("Test.Twice")->Duplicate);
		CHECK_FALSE(UI::ItemProbe::Find("Test.Pill")->Duplicate);
		// Sizes follow the font: the pill is as tall as a frame.
		const UI::ItemProbe::Item pill = *UI::ItemProbe::Find("Test.Pill");
		harness.Frame([&]()
		{
			CHECK(pill.Max.y - pill.Min.y == doctest::Approx(ImGui::GetFrameHeight()));
			draw();
		});
	}
}
