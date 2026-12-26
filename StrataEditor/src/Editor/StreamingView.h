#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Renderer/DebugDraw.h>
#include <Strata/Renderer/SceneRenderer.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class RenderScene;
	class Scene;
	struct GraphicsDeviceInfo;

	// What the viewport shows: the scene as rendered, colored by what the streaming pillars do to it, its motion, its sun's
	// shadow cascades, or a lighting view (SceneRenderOptions::LightingView, in SceneLightingView's order).
	enum class ViewportDebugView : uint8_t
	{
		None = 0,
		Streaming, // Entities whose mesh, material or textures are still loading, or failed to
		LOD,       // Entities by the level of detail their mesh is drawn at
		Mip,       // Entities by how far their textures' resident mip levels are from those their view needs
		Motion,    // Every pixel's motion since the view's previous frame (SceneRenderOptions::ShowMotionVectors), not a tint
		Shadows,   // Every receiver pixel by screen pixels per shadow texel, with the cascades (SceneRenderOptions::ShowShadowView)
		// The lighting views (SceneLightingView), not tints either: lit surfaces shaded white, the ambient occlusion, the indirect
		// light alone, the luminance as EV100 bands, the albedo with values outside 0.03-0.85 marked, and global illumination's
		// voxels (the scene as the GI sees it), its light on white surfaces, the share of the sky surfaces see and its probes.
		Lighting,
		AmbientOcclusion,
		Indirect,
		Luminance,
		Albedo,
		Voxels,
		GlobalIllumination,
		OpenShare,
		Probes,
		// The light split by kind (SceneLightingView::Specular, Diffuse), and the lights each pixel's light cluster lists
		// (SceneLightingView::Clusters).
		Specular,
		Diffuse,
		Clusters,
		// What the frame's culling left out, as boxes (SceneRenderOptions::ShowCulled), and the edges of the triangles it drew
		// (SceneRenderOptions::ShowWireframe).
		Culled,
		Wireframe,
		// The light a path tracer finds in the scene, grainy at first and clean while nothing moves
		// (SceneRenderOptions::PathTracing): on GPUs with ray tracing, the normal picture elsewhere.
		PathTraced
	};

	// The lighting view a debug view shows (SceneLightingView::None for the others).
	SceneLightingView GetLightingView(ViewportDebugView view);

	// "none", "streaming", "lod", "mip", "motion", "shadows", "lighting", "ao", "indirect", "luminance", "albedo", "voxels", "gi",
	// "open", "probes", "specular", "diffuse", "clusters", "culled", "wireframe", "pathTraced" (the names commands and the saved viewport state use).
	const char* ViewportDebugViewToString(ViewportDebugView view);
	std::optional<ViewportDebugView> ViewportDebugViewFromString(std::string_view name);

	// Display colors (sRGB; alpha is the tint's opacity) of the debug views. Not saved: the editor's UI sets them from its
	// theme (Sulfur and Cinnabar; Malachite, Azurite, Sulfur and Cinnabar for the levels of detail and the mip levels).
	struct ViewportDebugColors
	{
		glm::vec4 Pending = { 0.91f, 0.76f, 0.30f, 0.65f };
		glm::vec4 Failed = { 0.90f, 0.33f, 0.29f, 0.65f };
		// Levels of detail 0, 1, 2 and 3 or higher.
		std::array<glm::vec4, 4> LOD = { {
			{ 0.24f, 0.75f, 0.55f, 0.55f },
			{ 0.30f, 0.56f, 0.88f, 0.55f },
			{ 0.91f, 0.76f, 0.30f, 0.55f },
			{ 0.90f, 0.33f, 0.29f, 0.55f } } };
		// Textures at the mip level their view needs, 1, 2, and 3 or more levels coarser (or still loading).
		std::array<glm::vec4, 4> Mip = { {
			{ 0.24f, 0.75f, 0.55f, 0.55f },
			{ 0.30f, 0.56f, 0.88f, 0.55f },
			{ 0.91f, 0.76f, 0.30f, 0.55f },
			{ 0.90f, 0.33f, 0.29f, 0.55f } } };
		// The viewport's cell bounds (CellBoundsOverlay): cells loading, loaded and unloading.
		glm::vec4 CellLoading = { 0.91f, 0.76f, 0.30f, 1.0f };
		glm::vec4 CellLoaded = { 0.84f, 0.55f, 0.27f, 1.0f };
		glm::vec4 CellUnloading = { 0.60f, 0.58f, 0.55f, 1.0f };
		// The Navigation overlay (EditorNavMesh): the walkable surface filled, the edges between its polygons, and its borders
		// (Azurite, as the theme's information color).
		glm::vec4 NavMeshFill = { 0.30f, 0.56f, 0.88f, 0.5f };
		glm::vec4 NavMeshEdge = { 0.30f, 0.56f, 0.88f, 0.25f };
		glm::vec4 NavMeshBorder = { 0.30f, 0.56f, 0.88f, 1.0f };
		// The ground of its doors: shut (Cinnabar: no agent passes) and open (Malachite).
		glm::vec4 NavDoorShut = { 0.90f, 0.33f, 0.29f, 0.6f };
		glm::vec4 NavDoorOpen = { 0.24f, 0.75f, 0.55f, 0.6f };
		// While the game plays: the way each NavAgent still has to go (its path's corners).
		glm::vec4 NavAgentPath = { 0.93f, 0.76f, 0.25f, 1.0f };
		// The shadows view's ramp (SceneRenderOptions::ShadowViewColors): at most one screen pixel per shadow texel, two, and four
		// or more (Malachite, Sulfur and Cinnabar).
		std::array<glm::vec4, 3> ShadowRatio = { {
			{ 0.24f, 0.75f, 0.55f, 1.0f },
			{ 0.91f, 0.76f, 0.30f, 1.0f },
			{ 0.90f, 0.33f, 0.29f, 1.0f } } };
		// The lighting views' luminance bands, albedo marks and background (SceneRenderOptions::LightingColors).
		LightingViewColors Lighting;
		// The wireframe view's lines (alpha their opacity) and the culled view's boxes: culled by their size, and by occlusion
		// (SceneRenderOptions::WireframeColor, CulledColors; the text's light, Sulfur and Cinnabar).
		glm::vec4 Wireframe = { 0.93f, 0.92f, 0.89f, 0.8f };
		std::array<glm::vec4, 2> Culled = { { { 0.91f, 0.76f, 0.30f, 1.0f }, { 0.90f, 0.33f, 0.29f, 1.0f } } };
	};

	// What a debug view found in the last Build, among the entities in the camera's view.
	struct StreamingViewStats
	{
		// Streaming view: entities whose mesh, material or a texture of it is still loading (none failed), and entities with
		// a failed one. Entities whose mesh is not there are drawn as placeholder boxes (at most c_MaxPlaceholderBoxes).
		uint32_t PendingEntities = 0;
		uint32_t FailedEntities = 0;
		uint32_t PlaceholderBoxes = 0;
		// LOD view: entities by the level of detail of their mesh (the last entry counts level 3 and higher), and per entry the
		// largest error in pixels (of the viewport height) of the levels drawn there, among levels chosen by their errors
		// (LODSelection::GetErrorPixels; 0 where there are none).
		std::array<uint32_t, 4> EntitiesPerLOD = {};
		std::array<float, 4> MaxErrorPixelsPerLOD = {};
		// Mip view: entities with textures, by the mip levels their worst texture lacks: none (resident at the level the views
		// need), 1, 2, and 3 or more (or a texture still loading).
		std::array<uint32_t, 4> EntitiesPerMipShortfall = {};
	};

	// The LOD view's legend name of a level (`last`: the entry that counts it and the higher ones): "LOD 1", "LOD 3+", with the
	// largest error drawn at it in pixels where it has one (StreamingViewStats::MaxErrorPixelsPerLOD): "LOD 2 (0.84 px)".
	std::string GetLODLegendName(size_t level, bool last, float errorPixels);

	// The luminance view's legend name of band `band` of `bands`, each one EV100 wide from the floor of `firstEV100`
	// (LightingViewColors): "EV 9"; the first takes what lies below ("EV <6"), the last what lies above ("EV 16+").
	std::string GetLuminanceLegendName(size_t band, size_t bands, float firstEV100);
	// The clusters view's bands (Overlay/LightingView.frag, in the luminance view's `bands` colors): none, 1, 2-3, 4-7, ...,
	// the last color taking what lies beyond. A cluster lists at most `capacity` lights (SceneRendererSpecification::
	// MaxLightsPerCluster, the frame's ClusterGrid.w), so only the bands up to the one holding the capacity can show: how many
	// those are, and each one's name, "No lights", "1 light", "2-3 lights", ..., the last "256 lights (full)" or
	// "256-300 lights (full at 300)".
	size_t GetClusterLegendBands(size_t bands, uint32_t capacity);
	std::string GetClusterLegendName(size_t band, size_t bands, uint32_t capacity);

	// The note under a lighting view's legend: the sun to sky ratio on flat ground and, for the occlusion and open views, their
	// value's median or, for the light views (not the albedo), the surfaces' EV100 median; "Measuring..." until statistics arrived.
	std::string GetLightingLegendNote(ViewportDebugView view, const std::optional<LightingViewStats>& stats);

	// The note under the voxels view's legend: the clipmap's levels, their voxel sizes and how many hold valid voxels, as
	// "levels 4, 10-80 cm, valid 4 of 4"; "No GI" without a clipmap.
	std::string GetVoxelLegendNote(const VoxelClipmap* clipmap);

	// The note under the probes view: cascade 0's live and dead probes (dead ones, inside solids, are drawn dark red) and the
	// field's size, as "probes 92160, dead 4210 (red); field 24 x 20 x 24 m"; "No GI" without a layout.
	std::string GetProbeLegendNote(const SceneRendererGPUStats& stats, const GlobalIlluminationLayout* layout);

	// The note over the path-traced view, a line each: how far its picture is, what it waits for, what this scene has that it leaves
	// out (PathTracing::DescribeMissing) and that waiting does not bring it. `coarseTextures`: ViewportRenderer::CountTexturesBelowWanted.
	// `showNormal`: the view is flipped to the normal picture, which `flipKey` (null without one) flips to and back. `unavailable`:
	// GetPathTracedViewUnavailable, which is then all the note says, as is a picture that could not be made.
	std::string GetPathTracedLegendNote(const SceneRendererStats& stats, uint32_t coarseTextures, bool showNormal, const char* flipKey,
		std::string_view unavailable);
	// The textures the path-traced view still waits for: those of materials rays can meet that are loading, and `coarseTextures`.
	uint32_t CountPathTracedWaitingTextures(const SceneRendererStats& stats, uint32_t coarseTextures);
	// Why a device draws no path-traced view, a sentence for people; empty when it does.
	std::string GetPathTracedViewUnavailable(const GraphicsDeviceInfo& device);
	// The same of the editor's device; empty without one, which draws no view at all.
	std::string GetPathTracedViewUnavailable();

	// Builds what a debug view draws over the viewport image for one frame: SceneRenderOptions::EntityTints (the drawn
	// entities' colors) and, in the streaming view, placeholder boxes for entities whose mesh is not there to draw. Works on
	// the scene's render proxies (RenderScene): the entities the renderer finds in the view, culled with the bounds it culls
	// with (a mesh's own, else those the asset pipeline recorded for it), with the same choice of mesh, material and
	// textures, and the level of detail it draws (LODSelection::SelectLOD). It observes streaming without changing it: asset
	// states are read and loaded objects peeked at (AssetManagerBase::PeekLoadedAsset), so no load starts and nothing counts
	// as used, and an asset only the view looks at is evicted like any other. Main thread only.
	class StreamingView
	{
	public:
		static constexpr uint32_t c_MaxPlaceholderBoxes = 4096;

		// Rebuilds the tints and adds placeholder boxes to `placeholders` (which the caller clears and draws). Entities outside
		// the camera's view get no tint. ViewportDebugView::None and Motion build nothing.
		// `lod`: the renderer's (SceneRenderer::GetLODCriteria).
		void Build(Scene& scene, ViewportDebugView view, const SceneCamera& camera, const LODCriteria& lod, const ViewportDebugColors& colors,
			DebugDraw& placeholders);

		std::span<const SceneEntityTint> GetTints() const { return m_Tints; }
		const StreamingViewStats& GetStats() const { return m_Stats; }
	private:
		enum class AssetStatus : uint8_t
		{
			Ready = 0,
			Pending,
			Failed,
			Unknown, // Not registered: the renderer ignores it (fallbacks), it never arrives
			NotLookedUp
		};

		AssetStatus GetStatus(AssetHandle handle);
		// The worst status of a material and the textures it uses.
		AssetStatus GetMaterialStatus(const RenderScene& renderScene, uint32_t materialSlot);
		void BuildStreaming(Scene& scene, const RenderScene& renderScene, const ViewportDebugColors& colors, DebugDraw& placeholders);
		void BuildLOD(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, const LODCriteria& lod, const ViewportDebugColors& colors);
		// The mip levels a material's worst texture lacks (Asset::GetDetailLevels: the finest level resident beyond the finest
		// one wanted): c_Loading while the material or a texture is still loading (or failed to), c_NoTextures for a material
		// without registered textures (nothing of it streams).
		uint32_t GetMaterialMipShortfall(const RenderScene& renderScene, uint32_t materialSlot);
		uint32_t GetTextureMipShortfall(AssetHandle texture);
		void BuildMip(Scene& scene, const RenderScene& renderScene, const ViewportDebugColors& colors);
	private:
		static constexpr uint32_t c_Loading = std::numeric_limits<uint32_t>::max();
		static constexpr uint32_t c_NoTextures = std::numeric_limits<uint32_t>::max() - 1;
		static constexpr uint32_t c_ShortfallNotLookedUp = std::numeric_limits<uint32_t>::max() - 2;

		std::vector<SceneEntityTint> m_Tints;
		StreamingViewStats m_Stats;
		// Per Build: the proxies in view, and each mesh's and material's status (a material's with its textures), looked up
		// once per slot of the render scene.
		std::vector<uint32_t> m_Visible;
		std::vector<AssetStatus> m_MeshStatuses;
		std::vector<AssetStatus> m_MaterialStatuses;
		std::unordered_map<AssetHandle, AssetStatus> m_TextureStatuses;
		// Mip view: each material's shortfall and each texture's, looked up once per Build.
		std::vector<uint32_t> m_MaterialShortfalls;
		std::unordered_map<AssetHandle, uint32_t> m_TextureShortfalls;
	};

}
