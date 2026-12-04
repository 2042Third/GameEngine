#include <doctest/doctest.h>

#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportRenderer.h"
#include "Panels/GameViewPanel.h"
#include "Perf/PerfUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "TestHelpers.h"
#include "UI/EditorPanelRegistry.h"

#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/Renderer.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_WarmupFrames = 60;    // A layout's new views allocate their targets and settle their temporal history
	constexpr uint32_t c_MeasuredFrames = 180;
	constexpr std::chrono::seconds c_SettleTime(8); // The showcase's textures stream in to what the views ask for

	// A windowed editor of 1920 x 1080 on a copy of the showcase, its frames inside device frames as the application runs
	// them, with the Game view docked beside the Scene view (as a person drags its tab), so that both show while playing.
	class ShowcaseEditor
	{
	public:
		ShowcaseEditor(GPUContext& gpu, const std::filesystem::path& project)
			: m_GPU(gpu), Editor({ ImVec2(1920.0f, 1080.0f), 1.0f }, MakeOptions(project))
		{
		}

		static EditorOptions MakeOptions(const std::filesystem::path& project)
		{
			EditorOptions options;
			options.ProjectPath = project;
			return options;
		}

		void Frames(uint32_t count)
		{
			for (uint32_t frame = 0; frame < count; frame++)
			{
				REQUIRE(m_GPU.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				Editor.Frames(1);
				m_GPU.GetDevice().EndFrame();
			}
		}

		bool FramesUntil(const std::function<bool()>& condition, std::chrono::seconds timeout = std::chrono::seconds(120))
		{
			const auto deadline = std::chrono::steady_clock::now() + timeout;
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (condition())
					return true;
				Frames(1);
			}
			return condition();
		}

		void FramesFor(std::chrono::seconds time)
		{
			const auto end = std::chrono::steady_clock::now() + time;
			while (std::chrono::steady_clock::now() < end)
				Frames(1);
		}

		// Runs a command through the editor's runner, with frames until it completed.
		void Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			auto completed = std::make_shared<std::optional<EditorCommandResult>>();
			Editor.Layer->GetCommandRunner().Run(Editor.Context(), Editor.Layer->GetCommands(), name, parameters,
				[completed](const EditorCommandResult& result) { *completed = result; });
			REQUIRE(FramesUntil([&]() { return completed->has_value(); }));
			INFO(name);
			INFO((*completed)->Error);
			REQUIRE((*completed)->Success);
		}

		// The median wall time of a frame: CPU and GPU together, since a device frame waits for the GPU's frames in flight.
		// Counts in `outRendered` the Scene view's views that rendered in every measured frame, and whether the Game view did.
		double MeasureFrames(uint32_t& outRendered, bool& outGameRendered)
		{
			Frames(c_WarmupFrames);
			std::array<uint64_t, EditorViewport::c_MaxViews> before = GetRenderCounts();
			const uint64_t gameBefore = GetGameRenderCount();
			std::vector<double> samples;
			samples.reserve(c_MeasuredFrames);
			for (uint32_t frame = 0; frame < c_MeasuredFrames; frame++)
			{
				const auto start = std::chrono::steady_clock::now();
				Frames(1);
				samples.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
			}
			const std::array<uint64_t, EditorViewport::c_MaxViews> after = GetRenderCounts();
			outRendered = 0;
			for (size_t index = 0; index < after.size(); index++)
				outRendered += after[index] >= before[index] + c_MeasuredFrames ? 1 : 0;
			outGameRendered = GetGameRenderCount() >= gameBefore + c_MeasuredFrames;
			return Perf::Summarize(samples).MedianMs;
		}

		// How many frames each of the Scene view's views and the Game view rendered so far.
		std::array<uint64_t, EditorViewport::c_MaxViews> GetRenderCounts()
		{
			std::array<uint64_t, EditorViewport::c_MaxViews> counts = {};
			EditorViewport& viewport = Editor.Context().GetViewport();
			for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
			{
				ViewportRenderer* renderer = viewport.GetView(slot).FindRenderer();
				counts[slot - 1] = renderer ? renderer->GetSceneRenderer().GetRenderCount() : 0;
			}
			return counts;
		}

		uint64_t GetGameRenderCount()
		{
			// Without making one: GetGameRenderer makes the renderer on first use.
			EditorViewport& viewport = Editor.Context().GetViewport();
			return viewport.HasGameRenderer() ? viewport.GetGameRenderer()->GetSceneRenderer().GetRenderCount() : 0;
		}

		// Splits the Scene view's dock node and docks the Game view on its right, between frames.
		void DockGameBesideScene()
		{
			EditorPanelRegistry& panels = Editor.Layer->GetPanels();
			ImGuiWindow* scene = Editor.FindPanelWindow(EditorPanels::c_Viewport);
			REQUIRE(scene);
			REQUIRE(scene->DockNode);
			const ImGuiID node = scene->DockNode->ID;
			ImGuiID sceneNode = 0;
			const ImGuiID gameNode = ImGui::DockBuilderSplitNode(node, ImGuiDir_Right, 0.35f, nullptr, &sceneNode);
			ImGui::DockBuilderDockWindow(panels.GetWindowName(EditorPanels::c_Game).c_str(), gameNode);
			ImGui::DockBuilderDockWindow(panels.GetWindowName(EditorPanels::c_Viewport).c_str(), sceneNode);
			ImGui::DockBuilderFinish(node);
		}
	private:
		GPUContext& m_GPU;
	public:
		HarnessEditor Editor;
	};

}

TEST_SUITE("PerfGPU.Editor")
{
	TEST_CASE("Four Scene views of the showcase cost at most what their ratio to one view's budget allows, also beside the Game view while playing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::string error;
		const std::filesystem::path project = CopySampleProject("Showcase", &error);
		REQUIRE_MESSAGE(!project.empty(), error);
		ShowcaseEditor showcase(gpu, project);
		showcase.Frames(2);
		REQUIRE(showcase.FramesUntil([&]() { return showcase.Editor.Context().GetSceneLoadStatus().IsFinished(); }));
		REQUIRE(showcase.Editor.Context().GetSceneLoadStatus().State == SceneLoadState::Ready);
		showcase.DockGameBesideScene();
		showcase.Frames(2);
		// Every view at Medium, the editor's default quality.
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
			showcase.Run("viewport.setSettings", { { "view", slot }, { "quality", "medium" } });
		showcase.Run("viewport.setLayout", { { "layout", "quad" } });
		showcase.FramesFor(c_SettleTime);
		showcase.Run("viewport.setLayout", { { "layout", "single" } });
		showcase.FramesFor(c_SettleTime);

		const GameViewPanel* game = showcase.Editor.Layer->GetPanels().Get<GameViewPanel>(EditorPanels::c_Game);
		REQUIRE(game);
		EditorPanelRegistry& panels = showcase.Editor.Layer->GetPanels();
		Perf::CheckBudgetsConfirmed({ "PerfGPU.Editor.QuadViewSingleFrame", "PerfGPU.Editor.QuadViewQuadFrame", "PerfGPU.Editor.QuadViewPlayingFrame",
			"PerfGPU.Editor.QuadViewQuadToSingle" }, [&]
		{
			// One view, then four, measured one after the other: the ratio holds whatever else the GPU does at the time.
			// Every frame measured renders every view shown (and while playing the Game view), no more, no fewer.
			uint32_t rendered = 0;
			bool gameRendered = false;
			// The Scene view alone: the Game view, which renders whenever it shows, closed.
			panels.SetOpen(EditorPanels::c_Game, false);
			showcase.Run("viewport.setLayout", { { "layout", "single" } });
			const double single = showcase.MeasureFrames(rendered, gameRendered);
			CHECK(rendered == 1);
			CHECK_FALSE(gameRendered);
			showcase.Run("viewport.setLayout", { { "layout", "quad" } });
			const double quad = showcase.MeasureFrames(rendered, gameRendered);
			CHECK(rendered == 4);
			CHECK_FALSE(gameRendered);
			// The Game view open again where it was docked, beside the Scene view.
			panels.SetOpen(EditorPanels::c_Game, true);
			showcase.Run("play.start");
			const double playing = showcase.MeasureFrames(rendered, gameRendered);
			CHECK(game->IsShown());
			CHECK(rendered == 4);
			CHECK(gameRendered);
			showcase.Run("play.stop");
			MESSAGE("Showcase at Medium, 1920 x 1080 editor: Single ", single, " ms, Quad ", quad, " ms, Quad beside the Game view playing ", playing,
				" ms per frame (medians)");
			return Perf::MetricValues { { "PerfGPU.Editor.QuadViewSingleFrame", single }, { "PerfGPU.Editor.QuadViewQuadFrame", quad },
				{ "PerfGPU.Editor.QuadViewPlayingFrame", playing }, { "PerfGPU.Editor.QuadViewQuadToSingle", single > 0.0 ? quad / single : 0.0 } };
		});
		showcase.Run("viewport.setLayout", { { "layout", "single" } });
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
