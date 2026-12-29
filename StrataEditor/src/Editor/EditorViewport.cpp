#include "Editor/EditorViewport.h"

#include "Editor/EditorContext.h"
#include "Editor/SceneBounds.h"
#include "Editor/UndoStack.h"

#include <Strata/Core/Assert.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <tuple>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr const char* c_StateFormat = "EditorViewport";
		constexpr int64_t c_StateVersion = 1;
		// In "Settings": the Resize tool is on, and "Gizmo" names the operation T returns to.
		constexpr const char* c_ResizeToolKey = "ResizeTool";
		// In "Settings": the Measure tool is on ("Gizmo" then says "None", which older editors read).
		constexpr const char* c_MeasureToolKey = "MeasureTool";
		// Editors before 0.10 stood characters in their rest pose by default and saved "rest" whether or not the person chose
		// it; this key marks files whose EditPose was written since the first frame became the default, and in files without
		// it "rest" reads as that default.
		constexpr const char* c_EditPoseKeptKey = "EditPoseKept";

	}

	////////////////////////////////////////////////////////////////////////////////
	// ViewportSettings
	////////////////////////////////////////////////////////////////////////////////

	nlohmann::json ViewportSettings::ToJson() const
	{
		return {
			{ "ShowGrid", ShowGrid },
			{ "ShowSelectionOutline", ShowSelectionOutline },
			{ "ShowSceneGizmos", ShowSceneGizmos },
			{ "AllColliders", AllColliders },
			{ "ShowJoints", ShowJoints },
			{ "ShowStats", ShowStats },
			{ "ShowRulers", ShowRulers },
			{ "PreviewLighting", PreviewLighting },
			{ "ShowGameUI", ShowGameUI },
			{ "CanvasMode", CanvasMode },
			{ "DebugView", ViewportDebugViewToString(DebugView) },
			{ "PilotGameCamera", PilotGameCamera },
			{ "CellBounds", CellBounds },
			{ "Navigation", Navigation },
			{ "SelectThrough", SelectThrough },
			{ "Quality", ViewportQualityToString(Quality) }
		};
	}

	bool ViewportSettings::FromJson(const nlohmann::json& json, std::string* outError)
	{
		// The tools' keys of the same object are ViewportToolSettings', which reads them itself.
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (!json.is_object())
			return fail("the viewport settings must be an object");

		ViewportSettings result = *this;
		for (const auto& [key, flag] : { std::pair<const char*, bool*> { "ShowGrid", &result.ShowGrid }, { "ShowSelectionOutline", &result.ShowSelectionOutline },
			{ "ShowSceneGizmos", &result.ShowSceneGizmos }, { "AllColliders", &result.AllColliders }, { "ShowJoints", &result.ShowJoints },
			{ "ShowStats", &result.ShowStats }, { "ShowRulers", &result.ShowRulers },
			{ "PreviewLighting", &result.PreviewLighting },
			{ "ShowGameUI", &result.ShowGameUI }, { "CanvasMode", &result.CanvasMode }, { "PilotGameCamera", &result.PilotGameCamera },
			{ "CellBounds", &result.CellBounds }, { "Navigation", &result.Navigation }, { "SelectThrough", &result.SelectThrough } })
		{
			if (const auto it = json.find(key); it != json.end())
			{
				if (!it->is_boolean())
					return fail(fmt::format("'{}' must be true or false", key));
				*flag = it->get<bool>();
			}
		}
		if (const auto it = json.find("DebugView"); it != json.end())
		{
			const std::optional<ViewportDebugView> view = it->is_string() ? ViewportDebugViewFromString(it->get<std::string>()) : std::nullopt;
			if (!view)
				return fail("'DebugView' must be \"none\", \"streaming\", \"lod\", \"mip\", \"motion\", \"shadows\", \"lighting\", \"ao\", \"indirect\", "
					"\"luminance\", \"albedo\", \"voxels\", \"gi\", \"open\", \"probes\", \"specular\", \"diffuse\", \"clusters\", \"culled\", "
					"\"wireframe\" or \"pathTraced\"");
			result.DebugView = *view;
		}
		if (const auto it = json.find("Quality"); it != json.end())
		{
			const std::optional<ViewportQuality> quality = it->is_string() ? ViewportQualityFromString(it->get<std::string>()) : std::nullopt;
			if (!quality)
				return fail("'Quality' must be \"project\", \"low\", \"medium\", \"high\" or \"ultra\"");
			result.Quality = *quality;
		}
		*this = result;
		return true;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Game view
	////////////////////////////////////////////////////////////////////////////////

	std::optional<glm::uvec2> GetGameViewFixedSize(const GameViewSettings& settings, const std::optional<glm::uvec2>& gameRequest)
	{
		switch (settings.Mode)
		{
			case GameViewMode::Fixed1920x1080: return glm::uvec2(1920, 1080);
			case GameViewMode::Fixed1280x720:  return glm::uvec2(1280, 720);
			case GameViewMode::Custom:         return glm::uvec2(settings.Width, settings.Height);
			case GameViewMode::GameRequest:
				if (gameRequest && gameRequest->x > 0 && gameRequest->y > 0)
					return *gameRequest;
				return std::nullopt;
			default:
				return std::nullopt;
		}
	}

	std::optional<float> GetGameViewAspectRatio(const GameViewSettings& settings, const std::optional<glm::uvec2>& gameRequest)
	{
		switch (settings.Mode)
		{
			case GameViewMode::Aspect16x9:  return 16.0f / 9.0f;
			case GameViewMode::Aspect16x10: return 16.0f / 10.0f;
			case GameViewMode::Aspect4x3:   return 4.0f / 3.0f;
			case GameViewMode::Aspect21x9:  return 21.0f / 9.0f;
			default:
				break;
		}
		if (const std::optional<glm::uvec2> size = GetGameViewFixedSize(settings, gameRequest))
			return static_cast<float>(size->x) / static_cast<float>(size->y);
		return std::nullopt;
	}

	GameViewFrame ComputeGameViewFrame(const GameViewSettings& settings, const glm::vec2& areaSize, const glm::vec2& pixelScale,
		const std::optional<glm::uvec2>& gameRequest)
	{
		GameViewFrame frame;
		if (!(areaSize.x >= 1.0f && areaSize.y >= 1.0f) || !std::isfinite(areaSize.x) || !std::isfinite(areaSize.y))
			return frame;
		const std::optional<float> aspect = GetGameViewAspectRatio(settings, gameRequest);
		if (!aspect)
		{
			frame.Size = areaSize;
			ViewportImageArea area;
			area.Size = areaSize;
			area.PixelScale = pixelScale;
			frame.RenderSize = area.GetPixelSize();
			return frame;
		}
		// The largest rectangle of the aspect ratio inside the area, centered on whole units (bars around it).
		glm::vec2 size(areaSize.x, areaSize.x / *aspect);
		if (size.y > areaSize.y)
			size = glm::vec2(areaSize.y * *aspect, areaSize.y);
		size = glm::max(glm::floor(size), glm::vec2(1.0f));
		frame.Size = size;
		frame.Offset = glm::floor((areaSize - size) * 0.5f);
		if (const std::optional<glm::uvec2> fixed = GetGameViewFixedSize(settings, gameRequest))
		{
			frame.RenderSize = *fixed;
			return frame;
		}
		// The rectangle's pixels, its height from its width so the image keeps the aspect ratio to the pixel.
		const glm::vec2 scale = ViewportImageArea::ChoosePixelScale(pixelScale, glm::vec2(1.0f));
		const uint32_t width = std::max(1u, static_cast<uint32_t>(std::lround(size.x * scale.x)));
		const uint32_t height = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(width) / *aspect)));
		frame.RenderSize = glm::uvec2(width, height);
		return frame;
	}

	////////////////////////////////////////////////////////////////////////////////
	// ViewportImageArea
	////////////////////////////////////////////////////////////////////////////////

	glm::uvec2 ViewportImageArea::GetPixelSize() const
	{
		const glm::vec2 pixels = glm::max(Size * PixelScale, glm::vec2(0.0f));
		if (!std::isfinite(pixels.x) || !std::isfinite(pixels.y))
			return glm::uvec2(0);
		return glm::uvec2(pixels);
	}

	glm::vec2 ViewportImageArea::ChoosePixelScale(const glm::vec2& viewportScale, const glm::vec2& displayScale)
	{
		auto valid = [](const glm::vec2& scale) { return scale.x > 0.0f && scale.y > 0.0f && std::isfinite(scale.x) && std::isfinite(scale.y); };
		if (valid(viewportScale))
			return viewportScale;
		if (valid(displayScale))
			return displayScale;
		return glm::vec2(1.0f);
	}

	std::optional<glm::uvec2> ViewportImageArea::ToPixel(const glm::vec2& position) const
	{
		const glm::uvec2 size = GetPixelSize();
		const glm::vec2 local = position - Min;
		if (size.x == 0 || size.y == 0 || !(local.x >= 0.0f && local.y >= 0.0f && local.x < Size.x && local.y < Size.y))
			return std::nullopt;
		// Pixels are cut off at the image's last full pixel, so positions in the remainder land on it.
		return glm::min(glm::uvec2(local * PixelScale), size - glm::uvec2(1));
	}

	////////////////////////////////////////////////////////////////////////////////
	// EditorViewport
	////////////////////////////////////////////////////////////////////////////////

	EditorViewport::EditorViewport()
		: m_Views { SceneView(1), SceneView(2), SceneView(3), SceneView(4) }
	{
	}

	EditorViewport::~EditorViewport() = default;

	SceneView& EditorViewport::GetView(uint32_t slot)
	{
		ST_ASSERT(slot >= 1 && slot <= c_MaxViews, "No view {}", slot);
		return m_Views[slot >= 1 && slot <= c_MaxViews ? slot - 1 : 0];
	}

	const SceneView& EditorViewport::GetView(uint32_t slot) const
	{
		ST_ASSERT(slot >= 1 && slot <= c_MaxViews, "No view {}", slot);
		return m_Views[slot >= 1 && slot <= c_MaxViews ? slot - 1 : 0];
	}

	bool EditorViewport::SetActiveView(uint32_t slot)
	{
		if (!IsViewShown(slot))
			return false;
		if (m_ActiveView != slot)
		{
			m_ActiveView = slot;
			m_LayoutVersion++;
		}
		return true;
	}

	SceneViewSlots EditorViewport::GetShownViews() const
	{
		if (m_MaximizedFrom)
			return { m_ActiveView };
		return GetLayoutViews(m_Layout);
	}

	SceneViewSlots EditorViewport::GetLayoutViews(SceneLayout layout)
	{
		switch (layout)
		{
			case SceneLayout::SideBySide:
			case SceneLayout::Stacked:
				return { 1, 2 };
			case SceneLayout::Quad:
				return { 1, 2, 3, 4 };
			default:
				return { 1 };
		}
	}

	bool EditorViewport::IsViewShown(uint32_t slot) const
	{
		const SceneViewSlots shown = GetShownViews();
		return std::find(shown.begin(), shown.end(), slot) != shown.end();
	}

	void EditorViewport::SetLayout(SceneLayout layout)
	{
		const bool changed = layout != m_Layout || m_MaximizedFrom.has_value();
		// What Quad returns to when it is left (Ctrl+Alt+Q).
		const SceneLayout current = m_MaximizedFrom.value_or(m_Layout);
		if (layout == SceneLayout::Quad && current != SceneLayout::Quad)
			m_LayoutBeforeQuad = current;
		m_MaximizedFrom.reset();
		m_Layout = layout;
		for (uint32_t slot : GetShownViews())
		{
			if (slot != 1 && GetView(slot).GetPreparedLayout() != layout)
				PrepareView(GetView(slot), layout);
		}
		KeepActiveViewShown();
		if (changed)
			m_LayoutVersion++;
	}

	bool EditorViewport::ToggleMaximized(uint32_t slot)
	{
		if (m_MaximizedFrom)
		{
			const SceneLayout layout = *m_MaximizedFrom;
			m_MaximizedFrom.reset();
			m_Layout = layout;
			KeepActiveViewShown();
			m_LayoutVersion++;
			return true;
		}
		if (!IsViewShown(slot) || m_Layout == SceneLayout::Single)
			return false;
		m_MaximizedFrom = m_Layout;
		m_Layout = SceneLayout::Single;
		m_ActiveView = slot;
		m_LayoutVersion++;
		return true;
	}

	void EditorViewport::SetSplit(const glm::vec2& split)
	{
		const glm::vec2 clamped = glm::clamp(glm::vec2(std::isfinite(split.x) ? split.x : 0.5f, std::isfinite(split.y) ? split.y : 0.5f),
			glm::vec2(c_MinSplit), glm::vec2(c_MaxSplit));
		if (clamped != m_Split)
		{
			m_Split = clamped;
			m_LayoutVersion++;
		}
	}

	SceneViewRects EditorViewport::ComputeViewRects(const glm::vec2& min, const glm::vec2& size, float gap, float minViewSize) const
	{
		// Whole units: the sub-views' images sit on pixel boundaries and the gaps between them stay as wide as asked.
		const glm::vec2 area = glm::max(glm::floor(size), glm::vec2(0.0f));
		const float halfGap = std::max(gap, 0.0f) * 0.5f;
		// Where the split falls, moved so that both sides keep the minimum besides their half of the gap (halves when the area has
		// no room for two).
		const auto place = [minViewSize, halfGap](float extent, float fraction)
		{
			const float at = std::floor(extent * fraction);
			if (minViewSize <= 0.0f)
				return at;
			const float minimum = minViewSize + halfGap;
			if (extent < minimum * 2.0f)
				return std::floor(extent * 0.5f);
			return std::clamp(at, std::ceil(minimum), std::floor(extent - minimum));
		};
		const float column = place(area.x, m_Split.x);
		const float row = place(area.y, m_Split.y);
		const auto rect = [&](uint32_t slot, float x0, float y0, float x1, float y1)
		{
			// Inner edges give up half the gap each.
			const float left = x0 > 0.0f ? x0 + halfGap : x0;
			const float top = y0 > 0.0f ? y0 + halfGap : y0;
			const float right = x1 < area.x ? x1 - halfGap : x1;
			const float bottom = y1 < area.y ? y1 - halfGap : y1;
			return SceneViewRect { slot, min + glm::floor(glm::vec2(left, top)), glm::max(glm::floor(glm::vec2(right - left, bottom - top)), glm::vec2(0.0f)) };
		};
		if (m_MaximizedFrom)
			return { rect(m_ActiveView, 0.0f, 0.0f, area.x, area.y) };
		switch (m_Layout)
		{
			case SceneLayout::SideBySide:
				return { rect(1, 0.0f, 0.0f, column, area.y), rect(2, column, 0.0f, area.x, area.y) };
			case SceneLayout::Stacked:
				return { rect(1, 0.0f, 0.0f, area.x, row), rect(2, 0.0f, row, area.x, area.y) };
			case SceneLayout::Quad:
				// Blender's quad view: Top upper left, the perspective view upper right, Front lower left, Right lower right.
				return { rect(1, column, 0.0f, area.x, row), rect(2, 0.0f, 0.0f, column, row), rect(3, 0.0f, row, column, area.y),
					rect(4, column, row, area.x, area.y) };
			default:
				return { rect(1, 0.0f, 0.0f, area.x, area.y) };
		}
	}

	void EditorViewport::PrepareView(SceneView& view, SceneLayout layout)
	{
		// The axis the view has in this layout: Side by Side's second view looks down, Stacked's from the front, and Quad's
		// three are Blender's Top, Front and Right, their rotation locked.
		SceneViewAxis axis = SceneViewAxis::Top;
		bool locked = false;
		if (layout == SceneLayout::Stacked)
			axis = SceneViewAxis::Front;
		else if (layout == SceneLayout::Quad)
		{
			axis = view.GetSlot() == 2 ? SceneViewAxis::Top : (view.GetSlot() == 3 ? SceneViewAxis::Front : SceneViewAxis::Right);
			locked = true;
		}
		// From slot 1's view of the scene: its target, distance and lens, so the view shows what the person works on (an
		// orthographic view as high as view 1's is at its target), as Blender's quad view starts.
		EditorCamera camera = GetView(1).GetCamera();
		camera.SetRotationLocked(false);
		camera.SetProjection(CameraProjection::Perspective);
		camera.SetAxisView(axis, true);
		camera.SetRotationLocked(locked);
		view.GetCamera() = camera;
		view.SetPreparedLayout(layout);
	}

	void EditorViewport::CenterOnFirstView(uint32_t slot)
	{
		const EditorCamera& first = GetView(1).GetCamera();
		EditorCamera& camera = GetView(slot).GetCamera();
		camera.SetTarget(first.GetTarget());
		camera.SetDistance(first.GetDistance());
		camera.SetClipPlanes(first.GetNear(), first.GetFar());
	}

	void EditorViewport::KeepActiveViewShown()
	{
		if (!IsViewShown(m_ActiveView))
			m_ActiveView = GetShownViews().front();
	}

	ViewportRenderer* EditorViewport::GetGameRenderer()
	{
		if (!m_GameRenderer && Renderer::IsInitialized())
			m_GameRenderer = CreateScope<ViewportRenderer>("GameView");
		return m_GameRenderer.get();
	}

	ViewportRenderer* EditorViewport::GetCaptureRenderer()
	{
		if (!m_CaptureRenderer && Renderer::IsInitialized())
			// Captures wait for the levels their textures need and show them at once (no fade).
			m_CaptureRenderer = CreateScope<ViewportRenderer>("ViewportCapture", false);
		return m_CaptureRenderer.get();
	}

	Ref<ViewportRenderer> EditorViewport::GetSwitchedCaptureRenderer(const CaptureRendererSwitches& switches)
	{
		if (!Renderer::IsInitialized())
			return nullptr;
		if (!m_SwitchedCaptureRenderer || m_CaptureSwitches != switches)
		{
			m_SwitchedCaptureRenderer = CreateRef<ViewportRenderer>("ViewportCaptureSwitched", false, switches);
			m_CaptureSwitches = switches;
		}
		return m_SwitchedCaptureRenderer;
	}

	Ref<ViewportRenderer> EditorViewport::GetPathTracedCaptureRenderer(const CaptureRendererSwitches& switches)
	{
		if (!Renderer::IsInitialized())
			return nullptr;
		// One that a capture still holds stays that capture's.
		if (!m_PathTracedCaptureRenderer || m_PathTracedCaptureRenderer.use_count() > 1 || m_PathTracedCaptureSwitches != switches)
		{
			m_PathTracedCaptureRenderer = CreateRef<ViewportRenderer>("ViewportCapturePathTraced", false, switches);
			m_PathTracedCaptureSwitches = switches;
		}
		return m_PathTracedCaptureRenderer;
	}

	void EditorViewport::ApplyPick(EditorContext& context, Entity entity, ViewportPickMode mode)
	{
		if (entity && entity.GetScene() != context.GetActiveScene().get())
			entity = {};
		switch (mode)
		{
			case ViewportPickMode::Replace:
				if (entity)
					context.Select(entity.GetUUID());
				else
					context.ClearSelection();
				break;
			case ViewportPickMode::Toggle:
				if (entity && context.IsSelected(entity.GetUUID()))
					context.Deselect(entity.GetUUID());
				else if (entity)
					context.Select(entity.GetUUID(), true);
				break;
			case ViewportPickMode::Add:
				if (entity)
					context.Select(entity.GetUUID(), true);
				break;
		}
	}

	void EditorViewport::StoreSceneCamera(AssetHandle scene)
	{
		for (SceneView& view : m_Views)
			view.StoreSceneCamera(scene);
		if (!scene.IsValid())
			return;
		// A cursor never placed (or hidden) is the default one: nothing to keep.
		if (m_Cursor.Visible)
			m_SceneCursors.insert_or_assign(scene, m_Cursor);
		else
			m_SceneCursors.erase(scene);
		if (!m_Rulers.empty())
			m_SceneRulers.insert_or_assign(scene, m_Rulers);
		else
			m_SceneRulers.erase(scene);
	}

	void EditorViewport::RestoreSceneCursor(AssetHandle scene)
	{
		const auto it = m_SceneCursors.find(scene);
		m_Cursor = it != m_SceneCursors.end() ? it->second : SceneCursor();
		const auto rulers = m_SceneRulers.find(scene);
		m_Rulers = rulers != m_SceneRulers.end() ? rulers->second : std::vector<ViewportRuler>();
		m_RulersVersion++;
	}

	void EditorViewport::AddRuler(const ViewportRuler& ruler)
	{
		if (m_Rulers.size() >= ViewportRuler::c_MaxPerScene)
			m_Rulers.erase(m_Rulers.begin(), m_Rulers.begin() + static_cast<std::ptrdiff_t>(m_Rulers.size() - ViewportRuler::c_MaxPerScene + 1));
		m_Rulers.push_back(ruler);
		m_RulersVersion++;
	}

	bool EditorViewport::RemoveRuler(size_t index)
	{
		if (index >= m_Rulers.size())
			return false;
		m_Rulers.erase(m_Rulers.begin() + static_cast<std::ptrdiff_t>(index));
		m_RulersVersion++;
		return true;
	}

	void EditorViewport::ClearRulers()
	{
		m_Rulers.clear();
		m_RulersVersion++;
	}

	bool EditorViewport::CanRepeat(const UndoStack& undo) const
	{
		return m_Repeat && undo.GetLatestSerial() == m_Repeat->Serial && undo.GetRecordCount() == m_Repeat->RecordCount;
	}

	bool EditorViewport::RestoreSceneCamera(AssetHandle scene, std::vector<uint32_t>* outFrame)
	{
		bool restored = false;
		for (SceneView& view : m_Views)
		{
			const bool found = view.RestoreSceneCamera(scene);
			if (view.GetSlot() == 1)
				restored = found;
			else if (!found && view.IsPrepared() && outFrame)
				outFrame->push_back(view.GetSlot());
		}
		return restored;
	}

	void EditorViewport::PruneSceneCameras(const std::function<bool(AssetHandle)>& keep)
	{
		for (SceneView& view : m_Views)
			view.PruneSceneCameras(keep);
		std::erase_if(m_SceneCursors, [&keep](const auto& entry) { return !keep(entry.first); });
		std::erase_if(m_SceneRulers, [&keep](const auto& entry) { return !keep(entry.first); });
	}

	bool EditorViewport::IsPickPending() const
	{
		return std::any_of(m_Views.begin(), m_Views.end(), [](const SceneView& view) { return view.IsPickPending(); });
	}

	void EditorViewport::UpdatePicking(EditorContext& context)
	{
		for (SceneView& view : m_Views)
			view.UpdatePicking(context);
	}

	uint32_t EditorViewport::ReleaseHiddenViews()
	{
		const SceneView::Clock::time_point now = Now();
		// The views a maximized view hides count as shown while it shows: Ctrl+Space is meant to come back, often after
		// minutes, and the layout should return with its history and GI warm (a panel behind another tab still lets all go).
		const std::optional<SceneView::Clock::time_point> maximizedShown = m_MaximizedFrom ? GetActiveView().GetLastShown() : std::nullopt;
		if (maximizedShown)
		{
			for (uint32_t slot : GetLayoutViews(*m_MaximizedFrom))
			{
				SceneView& view = GetView(slot);
				if (view.FindRenderer() && (!view.GetLastShown() || *view.GetLastShown() < *maximizedShown))
					view.MarkShown(*maximizedShown);
			}
		}
		uint32_t released = 0;
		for (SceneView& view : m_Views)
			released += view.ReleaseIfHiddenSince(now) ? 1 : 0;
		return released;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Persistence
	////////////////////////////////////////////////////////////////////////////////

	nlohmann::json EditorViewport::ToJson() const
	{
		const SceneView& first = GetView(1);
		nlohmann::json cameras = nlohmann::json::object();
		for (const auto& [scene, camera] : first.GetSceneCameras())
			cameras[scene.ToString()] = camera.ToJson();
		nlohmann::json views = nlohmann::json::array();
		for (uint32_t slot = 2; slot <= c_MaxViews; slot++)
			views.push_back(GetView(slot).ToJson());
		nlohmann::json cursors = nlohmann::json::object();
		for (const auto& [scene, cursor] : m_SceneCursors)
			cursors[scene.ToString()] = cursor.ToJson();
		nlohmann::json rulers = nlohmann::json::object();
		for (const auto& [scene, sceneRulers] : m_SceneRulers)
			rulers[scene.ToString()] = RulersToJson(sceneRulers);
		return {
			{ "Strata", { { "Format", c_StateFormat }, { "Version", c_StateVersion } } },
			{ "Camera", first.GetCamera().ToJson() },
			{ "Cameras", std::move(cameras) },
			{ "Settings", GetSettingsJson() },
			{ "Views", std::move(views) },
			{ "Layout", SceneLayoutToString(m_Layout) },
			{ "LayoutBeforeQuad", SceneLayoutToString(m_LayoutBeforeQuad) },
			{ "ActiveView", m_ActiveView },
			{ "Split", { m_Split.x, m_Split.y } },
			{ "Maximized", m_MaximizedFrom ? nlohmann::json(SceneLayoutToString(*m_MaximizedFrom)) : nlohmann::json() },
			{ "Cursors", std::move(cursors) },
			{ "Rulers", std::move(rulers) },
			{ "Visibility", m_Visibility.ToJson() }
		};
	}

	nlohmann::json EditorViewport::GetSettingsJson() const
	{
		nlohmann::json settings = GetView(1).GetSavedSettings().ToJson();
		m_ToolSettings.WriteJson(settings);
		settings[c_EditPoseKeptKey] = true;
		// Older editors know no Resize gizmo and would reject the whole file: they read the tool T returns to, this one
		// "ResizeTool" too.
		if (m_ToolSettings.Gizmo == GizmoOperation::Resize)
		{
			settings["Gizmo"] = GizmoOperationToString(m_ToolSettings.ResizeReturn);
			settings[c_ResizeToolKey] = true;
		}
		else if (m_ToolSettings.Gizmo == GizmoOperation::Measure)
		{
			settings["Gizmo"] = GizmoOperationToString(GizmoOperation::None);
			settings[c_MeasureToolKey] = true;
		}
		return settings;
	}

	bool EditorViewport::FromJson(const nlohmann::json& json, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		const nlohmann::json* header = json.is_object() ? JsonUtils::Find(json, "Strata") : nullptr;
		if (!header || !header->is_object() || JsonUtils::GetString(*header, "Format") != c_StateFormat)
			return fail(fmt::format("not an editor viewport state (expected the format \"{}\")", c_StateFormat));
		const int64_t version = JsonUtils::GetInt(*header, "Version", 0);
		if (version < 1 || version > c_StateVersion)
			return fail(fmt::format("unsupported version {} (supported: 1 to {})", version, c_StateVersion));

		// Every part is validated before anything changes.
		const SceneView& first = GetView(1);
		EditorCamera camera = first.GetCamera();
		ViewportSettings settings = first.GetSettings();
		ViewportToolSettings toolSettings = m_ToolSettings;
		std::string error;
		if (const nlohmann::json* cameraJson = JsonUtils::Find(json, "Camera"); cameraJson && !camera.FromJson(*cameraJson, &error))
			return fail(fmt::format("camera: {}", error));
		if (const nlohmann::json* settingsJson = JsonUtils::Find(json, "Settings"); settingsJson
			&& (!settings.FromJson(*settingsJson, &error) || !toolSettings.ReadJson(*settingsJson, &error)))
		{
			return fail(fmt::format("settings: {}", error));
		}
		if (const nlohmann::json* settingsJson = JsonUtils::Find(json, "Settings"))
		{
			const nlohmann::json* kept = JsonUtils::Find(*settingsJson, c_EditPoseKeptKey);
			if (kept && !kept->is_boolean())
				return fail(fmt::format("settings: '{}' must be true or false", c_EditPoseKeptKey));
			if (JsonUtils::Find(*settingsJson, "EditPose") && !(kept && kept->get<bool>()) && toolSettings.EditPose == AnimationEditPose::Rest)
				toolSettings.EditPose = AnimationEditPose::ClipStart;
			if (const nlohmann::json* resize = JsonUtils::Find(*settingsJson, c_ResizeToolKey))
			{
				if (!resize->is_boolean())
					return fail(fmt::format("settings: '{}' must be true or false", c_ResizeToolKey));
				if (resize->get<bool>() && toolSettings.Gizmo != GizmoOperation::Resize)
				{
					toolSettings.ResizeReturn = toolSettings.Gizmo;
					toolSettings.Gizmo = GizmoOperation::Resize;
				}
			}
			if (const nlohmann::json* measure = JsonUtils::Find(*settingsJson, c_MeasureToolKey))
			{
				if (!measure->is_boolean())
					return fail(fmt::format("settings: '{}' must be true or false", c_MeasureToolKey));
				if (measure->get<bool>())
					toolSettings.Gizmo = GizmoOperation::Measure;
			}
		}
		const nlohmann::json* camerasJson = JsonUtils::Find(json, "Cameras");
		std::map<AssetHandle, EditorCamera> sceneCameras;
		if (camerasJson)
		{
			if (!camerasJson->is_object())
				return fail("'Cameras' must be an object of scene handles");
			for (const auto& [key, value] : camerasJson->items())
			{
				const std::optional<UUID> scene = UUID::FromString(key);
				if (!scene || !scene->IsValid())
					return fail(fmt::format("cameras: '{}' is not a scene handle", key));
				// Unset values take the defaults, not the current camera's.
				EditorCamera sceneCamera;
				if (!sceneCamera.FromJson(value, &error))
					return fail(fmt::format("camera of scene {}: {}", key, error));
				sceneCameras.insert_or_assign(*scene, sceneCamera);
			}
		}
		// The scenes' 3D cursors (a file from before them has none).
		std::map<AssetHandle, SceneCursor> sceneCursors;
		if (const nlohmann::json* cursorsJson = JsonUtils::Find(json, "Cursors"))
		{
			if (!cursorsJson->is_object())
				return fail("'Cursors' must be an object of scene handles");
			for (const auto& [key, value] : cursorsJson->items())
			{
				const std::optional<UUID> scene = UUID::FromString(key);
				if (!scene || !scene->IsValid())
					return fail(fmt::format("cursors: '{}' is not a scene handle", key));
				const std::optional<SceneCursor> cursor = SceneCursor::FromJson(value, SceneCursor(), &error);
				if (!cursor)
					return fail(fmt::format("cursor of scene {}: {}", key, error));
				sceneCursors.insert_or_assign(*scene, *cursor);
			}
		}
		// The scenes' rulers (a file from before them has none).
		std::map<AssetHandle, std::vector<ViewportRuler>> sceneRulers;
		if (const nlohmann::json* rulersJson = JsonUtils::Find(json, "Rulers"))
		{
			if (!rulersJson->is_object())
				return fail("'Rulers' must be an object of scene handles");
			for (const auto& [key, value] : rulersJson->items())
			{
				const std::optional<UUID> scene = UUID::FromString(key);
				if (!scene || !scene->IsValid())
					return fail(fmt::format("rulers: '{}' is not a scene handle", key));
				std::optional<std::vector<ViewportRuler>> rulers = RulersFromJson(value, &error);
				if (!rulers)
					return fail(fmt::format("rulers of scene {}: {}", key, error));
				if (!rulers->empty())
					sceneRulers.insert_or_assign(*scene, std::move(*rulers));
			}
		}
		// The other views, each from its defaults (a file from before the views has none).
		std::array<nlohmann::json, c_MaxViews> views;
		if (const nlohmann::json* viewsJson = JsonUtils::Find(json, "Views"))
		{
			if (!viewsJson->is_array())
				return fail("'Views' must be an array");
			for (const nlohmann::json& viewJson : *viewsJson)
			{
				const nlohmann::json* slotJson = viewJson.is_object() ? JsonUtils::Find(viewJson, "View") : nullptr;
				if (!slotJson || !slotJson->is_number_integer() || slotJson->get<int64_t>() < 2 || slotJson->get<int64_t>() > c_MaxViews)
					return fail(fmt::format("views: each needs a \"View\" from 2 to {}", c_MaxViews));
				const size_t slot = static_cast<size_t>(slotJson->get<int64_t>());
				if (!views[slot - 1].is_null())
					return fail(fmt::format("views: view {} is given twice", slot));
				SceneView check(static_cast<uint32_t>(slot));
				if (!check.FromJson(viewJson, &error))
					return fail(fmt::format("view {}: {}", slot, error));
				views[slot - 1] = viewJson;
			}
		}
		const auto readLayout = [&json, &fail](const char* key, SceneLayout fallback, std::optional<SceneLayout>& outLayout)
		{
			outLayout = fallback;
			const nlohmann::json* value = JsonUtils::Find(json, key);
			if (!value)
				return true;
			outLayout = value->is_string() ? SceneLayoutFromString(value->get<std::string>()) : std::nullopt;
			if (!outLayout)
				return fail(fmt::format("'{}' must be \"single\", \"sideBySide\", \"stacked\" or \"quad\"", key));
			return true;
		};
		std::optional<SceneLayout> layout;
		std::optional<SceneLayout> beforeQuad;
		if (!readLayout("Layout", SceneLayout::Single, layout) || !readLayout("LayoutBeforeQuad", SceneLayout::Single, beforeQuad))
			return false;
		std::optional<SceneLayout> maximizedFrom;
		if (const nlohmann::json* maximized = JsonUtils::Find(json, "Maximized"); maximized && !maximized->is_null())
		{
			maximizedFrom = maximized->is_string() ? SceneLayoutFromString(maximized->get<std::string>()) : std::nullopt;
			if (!maximizedFrom || *maximizedFrom == SceneLayout::Single || *layout != SceneLayout::Single)
				return fail("'Maximized' must be null or the layout a maximized view returns to (the layout then being \"single\")");
		}
		int64_t activeView = 1;
		if (const nlohmann::json* active = JsonUtils::Find(json, "ActiveView"))
		{
			if (!active->is_number_integer() || active->get<int64_t>() < 1 || active->get<int64_t>() > c_MaxViews)
				return fail(fmt::format("'ActiveView' must be a view from 1 to {}", c_MaxViews));
			activeView = active->get<int64_t>();
		}
		glm::vec2 split(0.5f);
		if (const nlohmann::json* splitJson = JsonUtils::Find(json, "Split"))
		{
			if (!splitJson->is_array() || splitJson->size() != 2 || !(*splitJson)[0].is_number() || !(*splitJson)[1].is_number())
				return fail("'Split' must be two fractions [column, row]");
			split = glm::vec2((*splitJson)[0].get<float>(), (*splitJson)[1].get<float>());
			if (!(split.x >= c_MinSplit && split.x <= c_MaxSplit && split.y >= c_MinSplit && split.y <= c_MaxSplit))
				return fail(fmt::format("'Split' fractions must be from {} to {}", c_MinSplit, c_MaxSplit));
		}

		// The scenes' hidden and locked entities (a file from before them has none).
		const nlohmann::json* visibilityJson = JsonUtils::Find(json, "Visibility");
		if (visibilityJson)
		{
			EditorVisibility check;
			if (!check.FromJson(*visibilityJson, &error))
				return fail(fmt::format("visibility: {}", error));
		}

		// Files from before per-scene cameras only know the camera of the scene that was open.
		std::optional<EditorCamera> unassigned;
		if (!camerasJson)
			unassigned = camera;
		GetView(1).SetState(camera, settings, std::move(sceneCameras), unassigned);
		for (uint32_t slot = 2; slot <= c_MaxViews; slot++)
		{
			SceneView& view = GetView(slot);
			view.ResetState();
			if (!views[slot - 1].is_null())
				view.FromJson(views[slot - 1]);
		}
		m_ToolSettings = toolSettings;
		m_Layout = *layout;
		m_LayoutBeforeQuad = *beforeQuad == SceneLayout::Quad ? SceneLayout::Single : *beforeQuad;
		m_MaximizedFrom = maximizedFrom;
		m_Split = split;
		m_ActiveView = static_cast<uint32_t>(activeView);
		m_SceneCursors = std::move(sceneCursors);
		m_SceneRulers = std::move(sceneRulers);
		m_Visibility.FromJson(visibilityJson ? *visibilityJson : nlohmann::json::object());
		KeepActiveViewShown();
		m_LayoutVersion++;
		return true;
	}

	bool EditorViewport::Save(const std::filesystem::path& path, std::string* outError) const
	{
		if (!FileSystem::CreateDirectories(path.parent_path()) || !FileSystem::WriteText(path, JsonUtils::Dump(ToJson(), 1, '\t') + "\n"))
		{
			if (outError)
				*outError = fmt::format("cannot write '{}'", FileSystem::ToUTF8(path));
			return false;
		}
		return true;
	}

	bool EditorViewport::Load(const std::filesystem::path& path, std::string* outError)
	{
		const std::optional<std::string> text = FileSystem::ReadText(path);
		if (!text)
		{
			if (outError)
				*outError = fmt::format("cannot read '{}'", FileSystem::ToUTF8(path));
			return false;
		}
		std::string error;
		const std::optional<nlohmann::json> json = JsonUtils::Parse(*text, &error);
		if (!json)
		{
			if (outError)
				*outError = fmt::format("'{}' is not valid JSON: {}", FileSystem::ToUTF8(path), error);
			return false;
		}
		if (!FromJson(*json, &error))
		{
			if (outError)
				*outError = fmt::format("'{}': {}", FileSystem::ToUTF8(path), error);
			return false;
		}
		return true;
	}

	void EditorViewport::ResetState()
	{
		for (SceneView& view : m_Views)
			view.ResetState();
		m_ActiveView = 1;
		m_Layout = SceneLayout::Single;
		m_LayoutBeforeQuad = SceneLayout::Single;
		m_MaximizedFrom.reset();
		m_Split = glm::vec2(0.5f);
		m_LayoutVersion++;
		m_Cursor = SceneCursor();
		m_SceneCursors.clear();
		m_Rulers.clear();
		m_SceneRulers.clear();
		m_RulersVersion++;
		// The colors belong to the editor's theme, not to a project.
		const ViewportToolSettings theme = m_ToolSettings;
		m_ToolSettings = ViewportToolSettings();
		m_ToolSettings.SelectionColor = theme.SelectionColor;
		m_ToolSettings.Placement = theme.Placement;
		m_ToolSettings.DebugColors = theme.DebugColors;
		m_PlacementPreview.Clear();
		m_Visibility.Reset();
		m_LocalViewCameras = {};
	}

	void EditorViewport::SyncVisibility(EditorContext& context)
	{
		m_Visibility.Sync(context.GetActiveScene(), context.GetEditScene(), context.GetSceneHandle(), context.GetSelection(), m_ActiveView);
		// Local views Sync ended: another scene's stored cameras are dropped (they framed the scene that went); a view whose
		// entities were all deleted returns to where it was, as leaving it does.
		const std::array<EditorVisibility::LocalViewEnd, EditorVisibility::c_Views> ends = m_Visibility.TakeLocalViewEnds();
		for (uint32_t slot = 1; slot <= EditorVisibility::c_Views; slot++)
		{
			const EditorVisibility::LocalViewEnd end = ends[slot - 1];
			if (end == EditorVisibility::LocalViewEnd::None)
				continue;
			std::optional<EditorCamera> camera = TakeLocalViewCamera(slot);
			if (end == EditorVisibility::LocalViewEnd::Emptied && camera)
				GetView(slot).GetCamera() = *camera;
		}
	}

	void EditorViewport::SetLocalViewCamera(uint32_t slot, const EditorCamera& camera)
	{
		ST_ASSERT(slot >= 1 && slot <= c_MaxViews, "View {} does not exist", slot);
		if (slot >= 1 && slot <= c_MaxViews)
			m_LocalViewCameras[slot - 1] = camera;
	}

	std::optional<EditorCamera> EditorViewport::TakeLocalViewCamera(uint32_t slot)
	{
		if (slot < 1 || slot > c_MaxViews)
			return std::nullopt;
		return std::exchange(m_LocalViewCameras[slot - 1], std::nullopt);
	}

}
