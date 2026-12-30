#include "Editor/ViewportRenderer.h"

#include "Editor/EditorCamera.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNavMesh.h"
#include "Editor/EditorWorld.h"
#include "Editor/EditorViewport.h"
#include "Editor/PlacementPreview.h"
#include "Editor/SceneEdit.h"
#include "Editor/VFXPreview.h"
#include "Editor/ViewportToolSettings.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneGizmos.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Renderer/TextureStreamer.h>
#include <Strata/Scene/Scene.h>
#include <Strata/World/WorldStreamingSystem.h>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Strata
{

	std::optional<ViewportView> ResolveViewportView(EditorContext& context, ViewportCameraSource source, float aspectRatio, std::string* outError,
		uint32_t slot)
	{
		Scene& scene = *context.GetActiveScene();
		ViewportView view;
		const bool wantsSceneCamera = source == ViewportCameraSource::Scene || (source == ViewportCameraSource::Automatic && context.GetSceneState() == SceneState::Play);
		if (wantsSceneCamera)
		{
			if (Entity camera = scene.GetPrimaryCameraEntity())
			{
				view.Camera = SceneCamera::FromEntity(scene, camera, aspectRatio);
				view.Lens = CameraLens::FromEntity(scene, camera);
				view.FromScene = true;
				return view;
			}
			if (source == ViewportCameraSource::Scene)
			{
				if (outError)
					*outError = "The scene has no active entity with a Camera component marked Primary";
				return std::nullopt;
			}
			view.Notice = "The scene has no primary camera: showing the editor camera";
		}
		const EditorViewport& viewport = context.GetViewport();
		const EditorCamera& camera = slot == 0 ? viewport.GetCamera() : viewport.GetView(slot).GetCamera();
		view.Camera = camera.GetSceneCamera(aspectRatio);
		view.SetEditorGrid(camera);
		view.EditorOverlays = true;
		// The editor camera asked for by name is always a view for working on the scene (the Scene view while the game
		// plays); the automatic choice's fallback while playing shows the running game as it is.
		view.EditorView = source == ViewportCameraSource::Editor || context.GetSceneState() != SceneState::Play;
		return view;
	}

	void ViewportView::SetEditorGrid(const EditorCamera& camera)
	{
		GridPlane = SceneGridPlane::XZ;
		GridBehindScene = false;
		if (camera.IsOrthographic())
		{
			// An axis view faces its plane; free orthographic views keep the ground.
			switch (camera.GetAxis())
			{
				case SceneViewAxis::Front:
				case SceneViewAxis::Back:
					GridPlane = SceneGridPlane::XY;
					break;
				case SceneViewAxis::Right:
				case SceneViewAxis::Left:
					GridPlane = SceneGridPlane::YZ;
					break;
				default:
					break;
			}
			GridBehindScene = GridPlane != SceneGridPlane::XZ;
			GridFadeDistance = 0.0f;
			return;
		}
		GridFadeDistance = std::max(c_MinGridFadeDistance, c_GridFadePerDistance * camera.GetDistance());
	}

	namespace
	{

		// ResolveSceneView's camera: the scene's with Game camera on, else the view's editor camera.
		std::optional<ViewportView> ResolveSceneViewCamera(EditorContext& context, float aspectRatio, uint32_t slot)
		{
			const EditorViewport& viewport = context.GetViewport();
			const ViewportSettings& settings = slot == 0 ? viewport.GetSettings() : viewport.GetView(slot).GetSettings();
			if (settings.PilotGameCamera)
			{
				if (std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Scene, aspectRatio, nullptr, slot))
				{
					view->EditorOverlays = true;
					view->EditorView = true;
					return view;
				}
			}
			std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Editor, aspectRatio, nullptr, slot);
			if (view && settings.PilotGameCamera)
				view->Notice = "The scene has no primary camera: showing the editor camera";
			return view;
		}

	}

	SceneGizmoSettings MakeViewGizmoSettings(const ViewportSettings& settings, std::span<const Entity> outlined)
	{
		SceneGizmoSettings gizmos;
		gizmos.AllColliders = settings.AllColliders;
		gizmos.ColliderEntities = outlined;
		// Light ranges only for the selection: the spheres of many lights would cover the scene.
		gizmos.AllLightRanges = false;
		gizmos.LightRangeEntities = outlined;
		// Camera frustums long only for the selection: the others are drawn short, as Blender's cameras, never crossing the view.
		gizmos.AllCameraFrustums = false;
		gizmos.CameraFrustumEntities = outlined;
		// Every joint's anchor (muted), and the whole gizmo of the selection's joints and of the joints of selected bodies.
		gizmos.Joints = settings.ShowJoints;
		gizmos.AllJoints = false;
		gizmos.JointEntities = outlined;
		// Decals' boxes and arrows for the selection, icons for the others (a level's many decals would cover it in boxes).
		gizmos.AllDecals = false;
		gizmos.DecalEntities = outlined;
		// Mirrors' outlines always, the way they mirror for the selection.
		gizmos.AllPlaneArrows = false;
		gizmos.PlaneEntities = outlined;
		return gizmos;
	}

	std::optional<ViewportView> ResolveSceneView(EditorContext& context, float aspectRatio, uint32_t slot)
	{
		std::optional<ViewportView> view = ResolveSceneViewCamera(context, aspectRatio, slot);
		// A Scene view leaves out what is hidden for editing and what its local view does not isolate, through the scene's
		// camera too: it is still the editor's view.
		if (view)
			view->Visibility = context.GetViewport().GetVisibility().GetViewFilter(slot == 0 ? context.GetViewport().GetActiveViewSlot() : slot);
		return view;
	}

	std::optional<ViewportView> ResolveGameView(EditorContext& context, ViewportRenderer& renderer, float aspectRatio, std::string* outError)
	{
		if (std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Scene, aspectRatio, outError))
			return view;
		if (!renderer.HasOverlayContent(*context.GetActiveScene()))
			return std::nullopt;
		if (outError)
			outError->clear();
		// GameRenderer's frame of a camera-less scene with UI: a default camera over nothing, cleared to black.
		ViewportView view;
		view.Camera.Projection = Math::PerspectiveReverseZ(view.Camera.VerticalFOV, aspectRatio, view.Camera.Near, view.Camera.Far);
		view.Camera.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		view.OverlayOnly = true;
		return view;
	}

	SceneRenderOptions GetViewportRenderOptions(const ViewportView& view, const ViewportSettings& settings)
	{
		SceneRenderOptions options;
		options.PreviewEnvironment = view.EditorView && settings.PreviewLighting;
		options.DrawScreenSpaceText = !view.EditorView || settings.ShowGameUI;
		options.ScreenView = view.ScreenView;
		options.ExcludeProxyBits = view.Visibility.Exclude;
		options.RequireProxyBits = view.Visibility.Require;
		return options;
	}

	namespace
	{

		constexpr std::pair<ViewportQuality, const char*> c_ViewportQualityNames[] = { { ViewportQuality::Project, "project" },
			{ ViewportQuality::Low, "low" }, { ViewportQuality::Medium, "medium" }, { ViewportQuality::High, "high" }, { ViewportQuality::Ultra, "ultra" } };

	}

	const char* ViewportQualityToString(ViewportQuality quality)
	{
		for (const auto& [value, name] : c_ViewportQualityNames)
		{
			if (value == quality)
				return name;
		}
		return "project";
	}

	std::optional<ViewportQuality> ViewportQualityFromString(std::string_view name)
	{
		for (const auto& [value, text] : c_ViewportQualityNames)
		{
			if (name == text)
				return value;
		}
		return std::nullopt;
	}

	RendererQualitySettings ResolveViewportQuality(ViewportQuality quality)
	{
		switch (quality)
		{
			case ViewportQuality::Low: return RendererQuality::GetPreset(RendererQualityPreset::Low);
			case ViewportQuality::Medium: return RendererQuality::GetPreset(RendererQualityPreset::Medium);
			case ViewportQuality::High: return RendererQuality::GetPreset(RendererQualityPreset::High);
			case ViewportQuality::Ultra: return RendererQuality::GetPreset(RendererQualityPreset::Ultra);
			case ViewportQuality::Project: break;
		}
		return RendererQuality::GetProjectQuality();
	}

	RendererQualitySettings GetSceneViewQuality(const ViewportView& view, ViewportQuality setting, const RendererQualitySettings& game)
	{
		return view.FromScene ? game : ResolveViewportQuality(setting);
	}

	namespace
	{

		struct BoolSwitch
		{
			const char* Name;
			std::optional<bool> CaptureRendererSwitches::* Member;
			const char* Description;
		};

		constexpr BoolSwitch c_BoolSwitches[] = {
			{ "FadeLevelsOfDetail", &CaptureRendererSwitches::FadeLevelsOfDetail, "Levels of detail cross-fade over a few frames instead of switching (captures: off)" },
			{ "GPUDriven", &CaptureRendererSwitches::GPUDriven, "The GPU-driven path where the device has it (true, the default) or the CPU path (false)" },
			{ "BatchAcrossMaterials", &CaptureRendererSwitches::BatchAcrossMaterials, "Instances of a mesh share draws whatever their materials (false: the CPU path splits them by material)" },
			{ "TextureStreaming", &CaptureRendererSwitches::TextureStreaming, "Textures stream at the levels the screen needs (false: every texture drawn is made resident whole)" },
			{ "SpecularAntiAliasing", &CaptureRendererSwitches::SpecularAntiAliasing, "Specular lobes widen by how much the shading normal changes across a pixel" },
			{ "VisibilityFeedback", &CaptureRendererSwitches::VisibilityFeedback, "GPU-driven frames take their asset requests from the GPU's visibility feedback" },
			{ "OcclusionCulling", &CaptureRendererSwitches::OcclusionCulling, "GPU-driven frames leave out what lies behind what the view draws" },
			{ "DitherOutput", &CaptureRendererSwitches::DitherOutput, "The 8-bit output is dithered (false shows the banding of gradients)" },
			{ "SpecularEnergyCompensation", &CaptureRendererSwitches::SpecularEnergyCompensation, "Specular light is compensated for multiple scattering "
				"(false: the single-scattering lobe, darker on rough surfaces)" },
			{ "HorizonFade", &CaptureRendererSwitches::HorizonFade, "Normals a normal map turns so far that they would reflect what lies under the surface are turned back to its horizon" },
			{ "HorizonCut", &CaptureRendererSwitches::HorizonCut, "Rough surfaces at a flat angle take the sky's and the probes' reflections from over "
				"the surface alone (false: from what lies under it too)" },
			{ "SpatialReflectionResolve", &CaptureRendererSwitches::SpatialReflectionResolve, "Spatial screen-space reflections are resolved over 5x5 pixels "
				"(false: each pixel's traced reflection as the march found it)" },
			{ "SpatialReflectionSkips", &CaptureRendererSwitches::SpatialReflectionSkips, "The march of spatial screen-space reflections skips depths that "
				"cannot matter (false: reads all; same picture, slower)" },
			{ "AmbientOcclusionDepthLevels", &CaptureRendererSwitches::AmbientOcclusionDepthLevels, "Ambient occlusion's far samples read coarser copies of the "
				"depth from Medium on (false: the full depth, slower)" } };

	}

	bool CaptureRendererSwitches::operator==(const CaptureRendererSwitches& other) const
	{
		for (const BoolSwitch& entry : c_BoolSwitches)
		{
			if (this->*entry.Member != other.*entry.Member)
				return false;
		}
		return GlobalIlluminationBounceGain == other.GlobalIlluminationBounceGain && FXAASubpixel == other.FXAASubpixel;
	}

	bool CaptureRendererSwitches::IsSet() const
	{
		return *this != CaptureRendererSwitches {};
	}

	void CaptureRendererSwitches::Apply(SceneRendererSpecification& specification) const
	{
		if (FadeLevelsOfDetail)
			specification.FadeLevelsOfDetail = *FadeLevelsOfDetail;
		if (GPUDriven)
			specification.GPUDriven = *GPUDriven ? GPUDrivenMode::Auto : GPUDrivenMode::Off;
		if (BatchAcrossMaterials)
			specification.BatchAcrossMaterials = *BatchAcrossMaterials;
		if (TextureStreaming)
			specification.TextureStreaming = *TextureStreaming;
		if (SpecularAntiAliasing)
			specification.SpecularAntiAliasing = *SpecularAntiAliasing;
		if (VisibilityFeedback)
			specification.VisibilityFeedback = *VisibilityFeedback;
		if (OcclusionCulling)
			specification.OcclusionCulling = *OcclusionCulling;
		if (DitherOutput)
			specification.DitherOutput = *DitherOutput;
		if (SpecularEnergyCompensation)
			specification.SpecularEnergyCompensation = *SpecularEnergyCompensation;
		if (HorizonFade)
			specification.HorizonFade = *HorizonFade;
		if (HorizonCut)
			specification.HorizonCut = *HorizonCut;
		if (SpatialReflectionResolve)
			specification.SpatialReflectionResolve = *SpatialReflectionResolve;
		if (SpatialReflectionSkips)
			specification.SpatialReflectionSkips = *SpatialReflectionSkips;
		if (AmbientOcclusionDepthLevels)
			specification.AmbientOcclusionDepthLevels = *AmbientOcclusionDepthLevels;
		if (GlobalIlluminationBounceGain)
			specification.GlobalIllumination.BounceGain = *GlobalIlluminationBounceGain;
		if (FXAASubpixel)
			specification.FXAASubpixel = *FXAASubpixel;
	}

	nlohmann::json CaptureRendererSwitches::ToJson() const
	{
		nlohmann::json result = nlohmann::json::object();
		for (const BoolSwitch& entry : c_BoolSwitches)
		{
			if (const std::optional<bool>& value = this->*entry.Member)
				result[entry.Name] = *value;
		}
		if (GlobalIlluminationBounceGain)
			result["GlobalIlluminationBounceGain"] = *GlobalIlluminationBounceGain;
		if (FXAASubpixel)
			result["FXAASubpixel"] = *FXAASubpixel;
		return result;
	}

	std::optional<CaptureRendererSwitches> CaptureRendererSwitches::FromJson(const nlohmann::json& value, std::string* outError)
	{
		const auto fail = [outError](std::string reason) -> std::optional<CaptureRendererSwitches>
		{
			if (outError)
				*outError = std::move(reason);
			return std::nullopt;
		};
		if (!value.is_object())
			return fail("must be an object of switches, e.g. {\"SpecularAntiAliasing\": false}");
		CaptureRendererSwitches switches;
		for (auto it = value.begin(); it != value.end(); ++it)
		{
			const std::string& name = it.key();
			const nlohmann::json& setting = it.value();
			const BoolSwitch* known = nullptr;
			for (const BoolSwitch& entry : c_BoolSwitches)
			{
				if (name == entry.Name)
					known = &entry;
			}
			if (known)
			{
				if (!setting.is_boolean())
					return fail(fmt::format("'{}' must be true or false", name));
				switches.*(known->Member) = setting.get<bool>();
			}
			else if (name == "GlobalIlluminationBounceGain")
			{
				const double gain = setting.is_number() ? setting.get<double>() : std::nan("");
				if (!std::isfinite(gain) || gain < 0.0 || gain > 1.0)
					return fail("'GlobalIlluminationBounceGain' must be a number from 0 (one bounce) to 1");
				switches.GlobalIlluminationBounceGain = static_cast<float>(gain);
			}
			else if (name == "FXAASubpixel")
			{
				const double amount = setting.is_number() ? setting.get<double>() : std::nan("");
				if (amount != SceneRendererSpecification::c_DefaultFXAASubpixel && amount != SceneRendererSpecification::c_WideFXAASubpixel)
					return fail("'FXAASubpixel' must be 0.25 or 0.75");
				switches.FXAASubpixel = static_cast<float>(amount);
			}
			else
			{
				std::string names;
				for (const BoolSwitch& entry : c_BoolSwitches)
					names += fmt::format("{}, ", entry.Name);
				return fail(fmt::format("has no switch '{}' (switches: {}GlobalIlluminationBounceGain, FXAASubpixel)", name, names));
			}
		}
		return switches;
	}

	nlohmann::json CaptureRendererSwitches::GetSchema(std::string description)
	{
		nlohmann::json properties = nlohmann::json::object();
		for (const BoolSwitch& entry : c_BoolSwitches)
			properties[entry.Name] = { { "type", "boolean" }, { "description", entry.Description } };
		properties["GlobalIlluminationBounceGain"] = { { "type", "number" }, { "minimum", 0.0 }, { "maximum", 1.0 },
			{ "description", "The share of last frame's light global illumination bounces again (1, the default; 0: one bounce)" } };
		properties["FXAASubpixel"] = { { "type", "number" }, { "enum", { SceneRendererSpecification::c_DefaultFXAASubpixel, SceneRendererSpecification::c_WideFXAASubpixel } },
			{ "description", "FXAA's sub-pixel aliasing removal: 0.25 (the default) or 0.75" } };
		return { { "type", "object" }, { "properties", std::move(properties) }, { "additionalProperties", false }, { "description", std::move(description) } };
	}

	ViewportRenderer::ViewportRenderer(const std::string& debugName, bool fades, const CaptureRendererSwitches& switches)
		: m_SingleImages(!fades)
	{
		SceneRendererSpecification specification;
		specification.DebugName = debugName;
		specification.FadeTextureLevels = fades;
		specification.FadeLevelsOfDetail = fades;
		// The capture renderer draws single pictures: every shadow view of every shadowed light in its first frame (no fades),
		// at the quality of the view it captures (its atlas is released with its targets after each picture).
		specification.SpreadLightingUpdates = fades;
		// A view somebody works in goes on as it is while what it comes to need compiles: global illumination switched on, the first
		// coated material, a lighting view.
		specification.WaitForPipelines = !fades;
		// Single pictures: global illumination voxelizes everything in its first frame (no budget spreads it).
		if (!fades)
		{
			specification.GlobalIllumination.VoxelizeTrianglesPerFrame = 0;
			specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0;
		}
		specification.MaxPlanarReflections = SceneRendererSpecification::c_MaxPlanarReflections; // As many as the quality says
		switches.Apply(specification);
		m_Renderer = CreateScope<SceneRenderer>(specification);
	}

	void ViewportRenderer::UpdateSelectionSubtrees(EditorContext& context, const Ref<Scene>& scene)
	{
		if (m_OutlinedValid && m_OutlinedScene.lock() == scene && m_OutlinedHierarchyVersion == scene->GetHierarchyVersion()
			&& m_OutlinedSelection == context.GetSelection())
			return;

		// Descendants are outlined too: selecting a model's root shows the whole model.
		m_Outlined.clear();
		std::unordered_set<UUID> outlined;
		for (UUID selected : context.GetSelection())
		{
			for (UUID id : SceneEdit::CollectSubtree(*scene, selected))
			{
				if (outlined.insert(id).second)
					m_Outlined.push_back(scene->GetEntityByUUID(id));
			}
		}
		// By handle: the scene gizmos look colliders up in the list (SceneGizmoSettings::ColliderEntities).
		std::sort(m_Outlined.begin(), m_Outlined.end(), [](const Entity& a, const Entity& b) { return a.GetHandle() < b.GetHandle(); });
		m_OutlinedSelection = context.GetSelection();
		m_OutlinedScene = scene;
		m_OutlinedHierarchyVersion = scene->GetHierarchyVersion();
		m_OutlinedValid = true;
	}

	SceneRenderOptions ViewportRenderer::MakeRenderOptions(const ViewportView& view, const ViewportSettings& settings, bool overlays, bool playing, bool prefab) const
	{
		SceneRenderOptions options = GetViewportRenderOptions(view, settings);
		// Prefab edit mode shows the prefab under the preview sun and sky whatever lights it has (a lamp prefab's own light adds
		// to them), as the prefab sits in a scene's daylight rather than alone in the dark.
		options.PreviewWhatIsMissing = options.PreviewEnvironment && prefab;
		// Only the game's camera blurs, while the game plays, in the live views: the editor camera never does (camera moves
		// made by editing are not the game's), and the capture renderer's single pictures never do (it renders a view again for
		// its settle frames while a running game moves).
		options.MotionBlur = !m_SingleImages && view.FromScene && playing;
		options.ShowGrid = overlays && settings.ShowGrid;
		return options;
	}

	bool ViewportRenderer::PrepareScene(Scene& scene, const ViewportSettings& settings, bool playing, bool prefab)
	{
		return !m_LastView || m_Renderer->PreparePipelines(scene, MakeRenderOptions(*m_LastView, settings, m_LastOverlays, playing, prefab), nullptr);
	}

	bool ViewportRenderer::Render(EditorContext& context, const glm::uvec2& size, const ViewportView& view, const ViewportSettings& settings, bool overlays,
		const RendererQualitySettings& quality, const PlacementPreview* placement)
	{
		const Ref<Scene>& scene = context.GetActiveScene();
		m_Renderer->SetViewportSize(size.x, size.y);
		m_Renderer->SetQuality(quality);
		m_LastView = view;
		m_LastView->HoverTint = {}; // An entity of a scene that may go
		m_LastOverlays = overlays;
		if (size.x == 0 || size.y == 0)
			return false;

		if (view.OverlayOnly)
		{
			// The scene's UI over an empty frame, as GameRenderer draws a scene without a camera (no overlays or debug view: there
			// is no scene to see).
			if (!m_EmptyScene)
			{
				m_EmptyScene = CreateScope<Scene>("Empty");
				PostProcessComponent& postProcess = m_EmptyScene->CreateEntity("PostProcess").AddComponent<PostProcessComponent>();
				postProcess.Tonemapper = TonemapOperator::None;
				postProcess.AutoExposure = false;
				postProcess.Exposure = 0.0f;
				postProcess.Vignette = 0.0f;
				postProcess.Bloom = false;
				postProcess.AmbientOcclusion = false;
				postProcess.AntiAliasing = false;
			}
			SceneRenderOptions options;
			options.OverlayScene = scene.get();
			options.ScreenView = view.ScreenView;
			const bool rendered = m_Renderer->Render(*m_EmptyScene, view.Camera, nullptr, options);
			if (rendered)
				OnRendered(context, view);
			return rendered;
		}

		SceneRenderOptions options = MakeRenderOptions(view, settings, overlays, context.IsPlaying(), context.IsEditingPrefab());
		// Another edited scene than the last one shown (a scene opened, prefab edit mode entered or left, play stopped) is
		// metered from its own frames at once, as a camera cut is, rather than adapted from the previous scene's brightness over
		// seconds (a prefab under the preview's few lux after a scene under a real sun's hundred thousand would show black), and
		// its history starts again. Play goes on from the edited scene's exposure: its running copy shows the same scene. A scene
		// the running game then switches to (Game::LoadScene, a restart) starts anew, as in the exported game (GameRenderer).
		const bool sameGame = context.IsPlaying() && m_RenderStamp.PlaySession == context.GetPlaySession();
		if (m_RenderedScene.lock() != scene && (!context.IsPlaying() || sameGame))
		{
			m_Renderer->ResetExposureAdaptation();
			m_Renderer->ResetHistory();
		}
		// Depth of field is a lens's, not a moment's: views and captures through a scene camera show it, playing or not.
		options.Lens = view.Lens;
		options.PlanarReflections = m_PlanarReflections;
		// A capture taken again is the same picture: its film grain keeps one pattern.
		if (m_SingleImages)
			options.GrainSeed = 0;
		m_DebugDraw.Clear();
		// The theme's colors are the tools' settings, shared by every view.
		const ViewportToolSettings& colors = context.GetViewport().GetToolSettings();
		options.SelectionColor = colors.SelectionColor;
		if (overlays)
		{
			options.GridPlane = view.GridPlane;
			options.GridFadeDistance = view.GridFadeDistance;
			options.GridBehindScene = view.GridBehindScene;
			// The selection's subtrees: outlined, and the entities whose colliders, light ranges and joints are drawn.
			if (settings.ShowSelectionOutline || settings.ShowSceneGizmos)
				UpdateSelectionSubtrees(context, scene);
			if (settings.ShowSelectionOutline)
				options.SelectedEntities = m_Outlined;
			if (settings.ShowSceneGizmos)
			{
				// The shapes read the cached world transforms.
				scene->UpdateWorldTransforms();
				SceneGizmoSettings gizmos = MakeViewGizmoSettings(settings, m_Outlined);
				gizmos.CameraAspectRatio = static_cast<float>(size.x) / static_cast<float>(size.y);
				// Shapes out of view or far away are left out; small ones become icons.
				const glm::mat4 inverseView = glm::inverse(view.Camera.View);
				SceneGizmoView gizmoView;
				gizmoView.ViewProjection = view.Camera.Projection * view.Camera.View;
				gizmoView.Position = view.Camera.Position;
				gizmoView.Right = glm::vec3(inverseView[0]);
				gizmoView.Up = glm::vec3(inverseView[1]);
				gizmoView.VerticalFOV = view.Camera.VerticalFOV;
				gizmoView.Orthographic = view.Camera.Orthographic;
				gizmoView.ViewportHeight = static_cast<float>(size.y);
				gizmos.View = gizmoView;
				gizmos.IconPixels *= std::clamp(colors.GizmoScale, 0.5f, 4.0f);
				// What the view hides for editing loses its shapes and icons too (a hidden light still lights).
				if (view.Visibility.IsActive())
				{
					gizmos.VisibilityScene = &RenderScene::Get(*scene);
					gizmos.Visibility = view.Visibility;
				}
				// Mirrors the frame before did not draw have faint outlines; one that is only out of view keeps its own. A view that draws none
				// because another one is active (SetPlanarReflections) says nothing of them.
				m_FaintPlanes.clear();
				if (m_RenderedScene.lock() == scene)
				{
					for (const PlanarReflection& reflection : m_Renderer->GetPlanarReflections())
					{
						if (reflection.State != PlanarReflectionOrder::State::Drawn && reflection.State != PlanarReflectionOrder::State::Preparing
							&& reflection.State != PlanarReflectionOrder::State::OutsideView && scene->GetRegistry().valid(reflection.Entity))
							m_FaintPlanes.push_back(Entity(reflection.Entity, scene.get()));
					}
					std::sort(m_FaintPlanes.begin(), m_FaintPlanes.end(), [](const Entity& a, const Entity& b) { return a.GetHandle() < b.GetHandle(); });
				}
				gizmos.FaintPlanes = m_FaintPlanes;
				gizmos.AllPlanesFaint = RendererQuality::GetPlanarReflectionCount(quality.PlanarReflections) == 0;
				DrawSceneGizmos(m_DebugDraw, *scene, gizmos);
				// The selected effects' emitter shapes, and the previewed effects' bounds when the preview shows them (the edited
				// scene's: in Play the preview does not run).
				VFXPreview::DrawGizmos(m_DebugDraw, *scene, m_Outlined, false);
				if (const VFXPreview* preview = context.FindVFXPreview(); preview && preview->GetShowBounds() && !context.IsPlaying())
					VFXPreview::DrawBounds(m_DebugDraw, *scene, preview->GetPreviewedEntities());
			}
			if (settings.CellBounds)
				DrawCellBounds(context, view);
			// The navigation mesh while the view asks for it, or, as a selected collider's shape is, while the selection's
			// primary entity is a NavMesh Surface, a NavAgent or a NavDoor (what was baked shows at once, the chip off).
			if (EditorNavMesh::IsOverlayShown(settings.Navigation, settings.ShowSceneGizmos, context.GetPrimarySelection()))
				context.GetNavMesh().DrawOverlay(*scene, view.Camera.Position, colors.DebugColors, m_DebugDraw);
		}
		// The ghost of a dragged asset: lines over the finished image, like the gizmos (no history, no entity id).
		const bool ghost = overlays && placement && (placement->GetKind() == PlacementPreview::Kind::Place || placement->GetKind() == PlacementPreview::Kind::Material);
		if (ghost)
			placement->Draw(m_DebugDraw, colors.Placement);
		// The debug view tints what is drawn and boxes what cannot be (meshes that are not there).
		m_StreamingView.Build(*scene, settings.DebugView, view.Camera, m_Renderer->GetLODCriteria(), colors.DebugColors, m_DebugDraw);
		options.EntityTints = m_StreamingView.GetTints();
		if (ghost && placement->GetKind() == PlacementPreview::Kind::Material && placement->GetTarget())
		{
			// The material's target first: an entity's first tint wins over the debug view's.
			const std::span<const SceneEntityTint> debugTints = m_StreamingView.GetTints();
			m_PlacementTints.clear();
			m_PlacementTints.push_back(SceneEntityTint { placement->GetTarget(), colors.Placement.Tint });
			m_PlacementTints.insert(m_PlacementTints.end(), debugTints.begin(), debugTints.end());
			options.EntityTints = m_PlacementTints;
		}
		// What a click would pick: a faint tint after the others (an entity's first tint wins, so the debug view's and the
		// placement's stay).
		if (overlays && view.HoverTint && view.HoverTint.GetScene() == scene.get())
		{
			const std::span<const SceneEntityTint> tints = options.EntityTints;
			m_HoverTints.assign(tints.begin(), tints.end());
			m_HoverTints.push_back(SceneEntityTint { view.HoverTint, view.HoverTintColor });
			options.EntityTints = m_HoverTints;
		}
		options.ShowMotionVectors = settings.DebugView == ViewportDebugView::Motion;
		options.ShowShadowView = settings.DebugView == ViewportDebugView::Shadows;
		options.ShadowViewColors = colors.DebugColors.ShadowRatio;
		options.LightingView = GetLightingView(settings.DebugView);
		options.LightingColors = colors.DebugColors.Lighting;
		options.ShowWireframe = settings.DebugView == ViewportDebugView::Wireframe;
		options.WireframeColor = colors.DebugColors.Wireframe;
		options.ShowCulled = settings.DebugView == ViewportDebugView::Culled;
		options.CulledColors = colors.DebugColors.Culled;
		options.PathTracing = m_PathTracing;
		options.PathTracing.Enabled = settings.DebugView == ViewportDebugView::PathTraced;
		if (!m_SingleImages)
			options.PathTracing.FrameMilliseconds = context.GetViewport().GetPathTracingMilliseconds();
		if (!m_DebugDraw.IsEmpty())
			options.DebugShapes = &m_DebugDraw;

		m_ShowedPlanarReflections = options.PlanarReflections && SceneRenderer::ShowsPlanarReflections(options.LightingView);
		const bool rendered = m_Renderer->Render(*scene, view.Camera, nullptr, options);
		if (rendered)
			OnRendered(context, view);
		return rendered;
	}

	PlanarReflectionReport ViewportRenderer::Describe(const PlanarReflection& reflection, Scene& scene) const
	{
		PlanarReflectionReport report;
		report.Plane = scene.GetRegistry().valid(reflection.Entity) ? Entity(reflection.Entity, &scene).GetUUID() : UUID::Null();
		report.State = reflection.State;
		report.Coverage = reflection.Coverage;
		report.Fade = reflection.Fade;
		report.Distance = reflection.Distance;
		if (reflection.State != PlanarReflectionOrder::State::Drawn)
			return report;
		report.Size = reflection.Size;
		const SceneRenderer* mirrored = m_Renderer->FindPlanarRenderer(reflection.Entity);
		const SceneRendererGPUStats& frame = m_Renderer->GetGPUStats();
		if (!mirrored || !mirrored->GetGPUStats().HasTimes || !frame.HasTimes)
			return report;
		// The passes on the surfaces run once for all planes: each takes an equal part.
		float surfaces = 0.0f;
		for (const GPUStageTime& stage : frame.StageMs)
		{
			if (stage.Stage == RendererGPUStages::Get().PlanarReflections)
				surfaces += stage.Milliseconds;
		}
		report.Milliseconds = mirrored->GetGPUStats().BusyMs + surfaces / static_cast<float>(std::max(m_Renderer->GetStats().PlanarReflections, 1u));
		return report;
	}

	std::vector<PlanarReflectionReport> ViewportRenderer::GetPlanarReflections() const
	{
		std::vector<PlanarReflectionReport> reports;
		if (const Ref<Scene> scene = m_RenderedScene.lock())
		{
			for (const PlanarReflection& reflection : m_Renderer->GetPlanarReflections())
				reports.push_back(Describe(reflection, *scene));
		}
		return reports;
	}

	std::optional<PlanarReflectionReport> ViewportRenderer::FindPlanarReflection(Entity entity) const
	{
		const Ref<Scene> scene = m_RenderedScene.lock();
		if (!scene || entity.GetScene() != scene.get())
			return std::nullopt;
		for (const PlanarReflection& reflection : m_Renderer->GetPlanarReflections())
		{
			if (reflection.Entity == entity.GetHandle())
				return Describe(reflection, *scene);
		}
		return std::nullopt;
	}

	std::optional<float> ViewportRenderer::GetFrameMilliseconds() const
	{
		const SceneRendererGPUStats& frame = m_Renderer->GetGPUStats();
		if (!frame.HasTimes)
			return std::nullopt;
		float milliseconds = frame.BusyMs;
		for (const PlanarReflection& reflection : m_Renderer->GetPlanarReflections())
		{
			if (const SceneRenderer* mirrored = m_Renderer->FindPlanarRenderer(reflection.Entity); mirrored && mirrored->GetGPUStats().HasTimes)
				milliseconds += mirrored->GetGPUStats().BusyMs;
		}
		return milliseconds;
	}

	void ViewportRenderer::OnRendered(EditorContext& context, const ViewportView& view)
	{
		m_RenderedScene = context.GetActiveScene();
		m_RenderStamp.RenderCount = m_Renderer->GetRenderCount();
		m_RenderStamp.PlaySession = context.IsPlaying() ? context.GetPlaySession() : 0;
		m_RenderStamp.FixedSteps = context.GetFixedStepCount();
		m_RenderStamp.FromScene = view.FromScene;
		m_ViewPosition = view.Camera.Position;
	}

	void ViewportRenderer::DrawCellBounds(EditorContext& context, const ViewportView& view)
	{
		const ViewportToolSettings& colors = context.GetViewport().GetToolSettings();
		if (context.IsPlaying())
		{
			const Ref<Scene>& scene = context.GetActiveScene();
			const WorldStreamingSystem* system = scene && scene->IsRunning() ? scene->GetSystem<WorldStreamingSystem>() : nullptr;
			if (system && system->GetStreamer())
				m_CellBounds.Draw(*system->GetStreamer(), view.Camera.Position, 1.0f, colors.DebugColors, m_DebugDraw);
			return;
		}
		if (const EditorWorld* world = context.GetWorld())
			m_CellBounds.Draw(world->GetStreamer(), view.Camera.Position, world->GetRadiusScale(), colors.DebugColors, m_DebugDraw);
	}

	uint32_t ViewportRenderer::CountTexturesBelowWanted() const
	{
		const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
		if (!manager)
			return 0;
		uint32_t count = 0;
		for (const VisibleTextureUse& use : m_Renderer->GetVisibleTextures())
		{
			// Looked up without requesting them: the frame that drew them did.
			const Ref<Asset> asset = manager->PeekLoadedAsset(use.Texture);
			if (!asset || asset->GetType() != AssetType::Texture)
				continue;
			// Level 0 is the finest: a resident level above the wanted one is coarser than the view needs.
			const uint32_t wanted = TextureStreamingPolicy::ComputeWantedLevel(use.Size, use.MipCount, use.UVScale, use.UVPixels);
			if (static_cast<const Texture&>(*asset).GetResidentLevel() > wanted)
				count++;
		}
		return count;
	}

}
