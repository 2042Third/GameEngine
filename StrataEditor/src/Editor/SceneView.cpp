#include "Editor/SceneView.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneBounds.h"
#include "Editor/SceneQuery.h"
#include "Editor/SceneRaycast.h"

#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		struct LayoutInfo
		{
			SceneLayout Layout;
			const char* Id;
			const char* Name;
		};

		// How far the first look at a place (content that is wider and deeper than it is tall, or that stands in surroundings)
		// looks down at least, in degrees.
		constexpr float c_FirstLookDown = 25.0f;

		constexpr std::array<LayoutInfo, 4> c_Layouts = { {
			{ SceneLayout::Single, "single", "Single" },
			{ SceneLayout::SideBySide, "sideBySide", "Side by Side" },
			{ SceneLayout::Stacked, "stacked", "Stacked" },
			{ SceneLayout::Quad, "quad", "Quad" } } };

		bool EqualsIgnoringCase(std::string_view a, std::string_view b)
		{
			return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y)
			{
				return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
			});
		}

	}

	const char* SceneLayoutToString(SceneLayout layout)
	{
		for (const LayoutInfo& info : c_Layouts)
		{
			if (info.Layout == layout)
				return info.Id;
		}
		return "single";
	}

	std::optional<SceneLayout> SceneLayoutFromString(std::string_view text)
	{
		for (const LayoutInfo& info : c_Layouts)
		{
			if (EqualsIgnoringCase(text, info.Id))
				return info.Layout;
		}
		return std::nullopt;
	}

	const char* GetSceneLayoutName(SceneLayout layout)
	{
		for (const LayoutInfo& info : c_Layouts)
		{
			if (info.Layout == layout)
				return info.Name;
		}
		return "Single";
	}

	uint64_t GetQualityMemoryBytes(const RendererQualitySettings& quality, glm::uvec2 size)
	{
		uint64_t bytes = 0;
		for (const RendererQuality::RowTraits& row : RendererQuality::GetRowTraits())
		{
			if (row.MemoryBytes)
				bytes += row.MemoryBytes(quality, size);
		}
		return bytes;
	}

	SceneView::SceneView(uint32_t slot)
		: m_Slot(slot)
	{
		ResetState();
	}

	SceneView::~SceneView() = default;

	float SceneView::GetAspectRatio() const
	{
		if (m_Size.x == 0 || m_Size.y == 0)
			return static_cast<float>(c_DefaultWidth) / static_cast<float>(c_DefaultHeight);
		return static_cast<float>(m_Size.x) / static_cast<float>(m_Size.y);
	}

	void SceneView::FlipPathTraced()
	{
		if (m_Settings.DebugView == ViewportDebugView::PathTraced)
			m_ShowNormalPicture = !m_ShowNormalPicture;
		else
			SetDebugView(ViewportDebugView::PathTraced);
	}

	ViewportSettings SceneView::GetSavedSettings() const
	{
		ViewportSettings settings = m_Settings;
		if (m_ShowNormalPicture)
			settings.DebugView = ViewportDebugView::None;
		return settings;
	}

	void SceneView::SetDebugView(ViewportDebugView view)
	{
		m_Settings.DebugView = view;
		m_ShowNormalPicture = false;
	}

	ViewportRenderer* SceneView::GetRenderer()
	{
		if (!m_Renderer && Renderer::IsInitialized())
			m_Renderer = CreateScope<ViewportRenderer>(m_Slot == 1 ? std::string("Viewport") : fmt::format("Viewport{}", m_Slot));
		return m_Renderer.get();
	}

	bool SceneView::ReleaseIfHiddenSince(Clock::time_point now)
	{
		if (!m_Renderer || !m_LastShown || m_Renderer->GetSize() == glm::uvec2(0))
			return false;
		if (std::chrono::duration<double>(now - *m_LastShown).count() < c_HiddenViewReleaseSeconds)
			return false;
		m_Renderer->ReleaseTargets();
		return true;
	}

	bool SceneView::Focus(EditorContext& context, std::span<const Entity> entities)
	{
		Scene& scene = *context.GetActiveScene();
		// Everything means everything the view shows: what is hidden for editing or outside its local view stays out.
		const AABB bounds = entities.empty() ? SceneBounds::GetSceneBounds(scene, nullptr, context.GetViewport().GetVisibility().GetViewFilter(m_Slot))
			: SceneBounds::GetEntitiesBounds(scene, entities);
		return m_Camera.Focus(bounds, GetAspectRatio());
	}

	void SceneView::Reveal(EditorContext& context, Entity entity)
	{
		constexpr float c_SmallestShown = 0.15f; // Of the view, along its larger side there
		const AABB bounds = SceneBounds::GetEntitiesBounds(*context.GetActiveScene(), std::span<const Entity>(&entity, 1));
		if (!bounds.IsValid())
			return;
		const glm::mat4 viewProjection = m_Camera.GetProjectionMatrix(GetAspectRatio()) * m_Camera.GetViewMatrix();
		const glm::vec4 middle = viewProjection * glm::vec4((bounds.Min + bounds.Max) * 0.5f, 1.0f);
		bool shown = middle.w > 0.0f && std::abs(middle.x) <= middle.w && std::abs(middle.y) <= middle.w;
		glm::vec2 low(std::numeric_limits<float>::max());
		glm::vec2 high(std::numeric_limits<float>::lowest());
		for (int corner = 0; corner < 8 && shown; corner++)
		{
			const glm::vec4 point = viewProjection * glm::vec4((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y,
				(corner & 4) ? bounds.Max.z : bounds.Min.z, 1.0f);
			if (point.w <= 0.0f)
				return; // The camera stands beside it: near enough
			low = glm::min(low, glm::vec2(point) / point.w);
			high = glm::max(high, glm::vec2(point) / point.w);
		}
		// The view is two wide and two high there.
		if (!shown || std::max(high.x - low.x, high.y - low.y) < c_SmallestShown * 2.0f)
			Focus(context, std::span<const Entity>(&entity, 1));
	}

	bool SceneView::FrameScene(EditorContext& context, std::vector<AssetHandle>* outPendingMeshes)
	{
		Scene& scene = *context.GetActiveScene();
		bool hasSurroundings = false;
		const AABB bounds = SceneBounds::GetContentBounds(scene, outPendingMeshes, &hasSurroundings);
		if (!bounds.IsValid())
			return false;
		EditorCamera camera = m_Camera;
		// The direction the game looks at the scene from is the one its author chose to show it, but never up from below, and a
		// place from above: a player's level eye would look at the wall around it. An axis view keeps its axis.
		if (camera.GetAxis() == SceneViewAxis::Free)
		{
			if (Entity primary = scene.GetPrimaryCameraEntity())
			{
				const glm::vec3 forward = glm::vec3(scene.GetWorldTransform(primary) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
				const float length = glm::length(forward);
				if (length > 1e-6f && std::isfinite(length))
				{
					const glm::vec3 direction = forward / length;
					const glm::vec3 size = bounds.GetSize();
					const bool isPlace = hasSurroundings || std::min(size.x, size.z) > size.y;
					const float highest = isPlace ? -c_FirstLookDown : 0.0f;
					const float pitch = std::min(glm::degrees(std::asin(std::clamp(direction.y, -1.0f, 1.0f))), highest);
					camera.SetOrientation(glm::degrees(std::atan2(-direction.x, -direction.z)), pitch);
				}
			}
		}
		if (!camera.FitBounds(bounds, GetAspectRatio()))
			return false;
		m_Camera = camera;
		return true;
	}

	void SceneView::StoreSceneCamera(AssetHandle scene)
	{
		if (scene.IsValid())
			m_SceneCameras.insert_or_assign(scene, m_Camera);
	}

	bool SceneView::RestoreSceneCamera(AssetHandle scene)
	{
		if (const auto it = m_SceneCameras.find(scene); it != m_SceneCameras.end())
		{
			m_Camera = it->second;
			return true;
		}
		// A state file from before per-scene cameras: its camera belongs to the scene that was open, which is the one the
		// project opens first.
		if (m_UnassignedCamera)
		{
			m_Camera = *m_UnassignedCamera;
			m_UnassignedCamera.reset();
			return true;
		}
		return false;
	}

	void SceneView::PruneSceneCameras(const std::function<bool(AssetHandle)>& keep)
	{
		std::erase_if(m_SceneCameras, [&keep](const auto& entry) { return !keep(entry.first); });
	}

	bool SceneView::RequestPick(const glm::uvec2& pixel, const glm::uvec2& imageSize, ViewportPickMode mode, const std::optional<ViewportPickRay>& pickRay)
	{
		if (!m_Renderer || m_Renderer->GetSize() != imageSize)
			return false;
		Scope<TextureReadback> readback = m_Renderer->GetSceneRenderer().ReadEntityIDAsync(pixel.x, pixel.y);
		if (!readback)
			return false;
		m_Pick = CreateScope<PendingPick>();
		m_Pick->Readback = std::move(readback);
		m_Pick->PickedScene = m_Renderer->GetRenderedScene();
		m_Pick->Mode = mode;
		m_Pick->Requested = Clock::now();
		m_Pick->Pixel = glm::vec2(pixel);
		m_Pick->PickRay = pickRay;
		return true;
	}

	bool SceneView::RequestBoxSelect(const SceneScreenRect& rect, const glm::uvec2& imageSize, BoxSelectMode mode, const SceneCamera& camera)
	{
		if (!m_Renderer)
			return false;
		Scope<ViewportSelection::BoxReadback> readback = ViewportSelection::BoxReadback::Start(m_Renderer->GetSceneRenderer(),
			m_Renderer->GetRenderedScene().lock(), imageSize, rect, camera, m_Slot, ViewportSelection::GetIconDistance(m_Settings.ShowSceneGizmos));
		if (!readback)
			return false;
		m_Box = CreateScope<PendingBox>();
		m_Box->Readback = std::move(readback);
		m_Box->Mode = mode;
		return true;
	}

	Entity SceneView::ResolvePick(EditorContext& context, Scene& scene, const PendingPick& pick, uint32_t id)
	{
		Entity entity = SceneRenderer::GetEntityFromID(scene, id);
		if (!pick.PickRay)
			return entity;
		EditorVisibility& visibility = context.GetViewport().GetVisibility();
		const SceneQueryFilter filter = visibility.MakeQueryFilter(m_Slot);
		const std::optional<LastClick> last = std::exchange(m_LastClick, std::nullopt);
		const std::vector<UUID>& selection = context.GetSelection();
		const bool again = last && pick.Mode == ViewportPickMode::Replace && glm::distance(last->Pixel, pick.Pixel) <= ViewportSelection::c_CycleRadiusPixels
			&& selection.size() == 1 && selection.front() == last->Picked;
		if (again)
		{
			// The second click at one spot: the next entity along the ray after the selected one (Blender's).
			const std::vector<SceneRayHit> hits = SceneQuery::CastAll(scene, pick.PickRay->CastRay, pick.PickRay->MaxDistance, filter);
			if (const Entity next = ViewportSelection::FindNextAlongRay(hits, last->Picked))
				entity = next;
		}
		else if (entity)
		{
			const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, pick.PickRay->CastRay, pick.PickRay->MaxDistance, {}, filter);
			// Locked: the click goes through to what is behind.
			if (visibility.IsLockedInScene(entity))
				entity = hit ? hit->HitEntity : Entity();
			// A decal where the click lands on its surface is what the person sees there: it is picked, and a second click at
			// that spot reaches the surface (the decal is no hit along the ray, so cycling starts from the image's entity).
			if (hit && hit->HitEntity == entity)
			{
				if (const Entity decal = ViewportSelection::FindDecalAt(scene, *hit, visibility, m_Slot))
					entity = decal;
			}
		}
		if (entity)
			m_LastClick = LastClick { pick.Pixel, entity.GetUUID() };
		return entity;
	}

	void SceneView::UpdatePicking(EditorContext& context)
	{
		if (m_Box)
		{
			bool failed = false;
			std::string error;
			if (const std::optional<std::vector<UUID>> found = m_Box->Readback->Poll(context, failed, &error))
			{
				ViewportSelection::Apply(context, *found, m_Box->Mode);
				m_Box.reset();
			}
			else if (failed)
			{
				ST_WARN("Box selection in the viewport failed: {}", error);
				m_Box.reset();
			}
		}
		if (!m_Pick)
			return;
		if (!m_Pick->Readback->IsReady())
		{
			if (Clock::now() - m_Pick->Requested > c_PickTimeout)
			{
				ST_WARN("Picking in the viewport timed out: the GPU did not finish the readback");
				m_Pick.reset();
			}
			return;
		}

		const Scope<PendingPick> pick = std::move(m_Pick);
		ReadbackImage image;
		if (!pick->Readback->GetResult(image) || image.Pixels.size() != sizeof(uint32_t))
			return;
		const Ref<Scene> scene = pick->PickedScene.lock();
		if (!scene || scene != context.GetActiveScene())
			return; // The clicked image showed another scene
		uint32_t id = 0;
		std::memcpy(&id, image.Pixels.data(), sizeof(id));
		EditorViewport::ApplyPick(context, ResolvePick(context, *scene, *pick, id), pick->Mode);
	}

	nlohmann::json SceneView::ToJson() const
	{
		nlohmann::json cameras = nlohmann::json::object();
		for (const auto& [scene, camera] : m_SceneCameras)
			cameras[scene.ToString()] = camera.ToJson();
		return {
			{ "View", m_Slot },
			{ "Camera", m_Camera.ToJson() },
			{ "Cameras", std::move(cameras) },
			{ "Settings", GetSavedSettings().ToJson() },
			{ "PreparedFor", m_PreparedLayout ? nlohmann::json(SceneLayoutToString(*m_PreparedLayout)) : nlohmann::json(nullptr) }
		};
	}

	bool SceneView::FromJson(const nlohmann::json& json, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (!json.is_object())
			return fail("a view must be an object");
		// Values the file does not have keep the view's defaults, not what it held.
		SceneView defaults(m_Slot);
		EditorCamera camera = defaults.m_Camera;
		ViewportSettings settings = defaults.m_Settings;
		std::string error;
		if (const nlohmann::json* cameraJson = JsonUtils::Find(json, "Camera"); cameraJson && !camera.FromJson(*cameraJson, &error))
			return fail(fmt::format("camera: {}", error));
		if (const nlohmann::json* settingsJson = JsonUtils::Find(json, "Settings"); settingsJson && !settings.FromJson(*settingsJson, &error))
			return fail(fmt::format("settings: {}", error));
		// The canvas mode is slot 1's.
		settings.CanvasMode = false;
		std::map<AssetHandle, EditorCamera> sceneCameras;
		if (const nlohmann::json* camerasJson = JsonUtils::Find(json, "Cameras"))
		{
			if (!camerasJson->is_object())
				return fail("'Cameras' must be an object of scene handles");
			for (const auto& [key, value] : camerasJson->items())
			{
				const std::optional<UUID> scene = UUID::FromString(key);
				if (!scene || !scene->IsValid())
					return fail(fmt::format("cameras: '{}' is not a scene handle", key));
				EditorCamera sceneCamera;
				if (!sceneCamera.FromJson(value, &error))
					return fail(fmt::format("camera of scene {}: {}", key, error));
				sceneCameras.insert_or_assign(*scene, sceneCamera);
			}
		}
		std::optional<SceneLayout> prepared;
		if (const nlohmann::json* preparedJson = JsonUtils::Find(json, "PreparedFor"); preparedJson && !preparedJson->is_null())
		{
			prepared = preparedJson->is_string() ? SceneLayoutFromString(preparedJson->get<std::string>()) : std::nullopt;
			if (!prepared || *prepared == SceneLayout::Single)
				return fail("'PreparedFor' must be null, \"sideBySide\", \"stacked\" or \"quad\"");
		}
		m_Camera = camera;
		m_Settings = settings;
		m_ShowNormalPicture = false;
		m_SceneCameras = std::move(sceneCameras);
		m_UnassignedCamera.reset();
		m_PreparedLayout = prepared;
		return true;
	}

	void SceneView::SetState(const EditorCamera& camera, const ViewportSettings& settings, std::map<AssetHandle, EditorCamera> sceneCameras,
		std::optional<EditorCamera> unassignedCamera)
	{
		m_Camera = camera;
		m_Settings = settings;
		m_ShowNormalPicture = false;
		m_SceneCameras = std::move(sceneCameras);
		m_UnassignedCamera = std::move(unassignedCamera);
	}

	void SceneView::ResetState()
	{
		m_Camera.Reset();
		m_SceneCameras.clear();
		m_UnassignedCamera.reset();
		m_Settings = ViewportSettings();
		m_ShowNormalPicture = false;
		// The extra views cost what Medium costs unless the person raises them (their cascades, probes and no GI).
		if (m_Slot != 1)
			m_Settings.Quality = ViewportQuality::Medium;
		m_Pick.reset();
		m_Box.reset();
		m_LastClick.reset();
		m_PreparedLayout.reset();
	}

}
