#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Math/Frustum.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/Atmosphere.h"
#include "Strata/Renderer/FontAtlasCache.h"
#include "Strata/Renderer/LODSelection.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/MaterialRipples.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRendererGlobalIllumination.h"
#include "Strata/Renderer/SceneVertexLayouts.h"
#include "Strata/Renderer/TextRenderer.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureStreamer.h"
#include "Strata/Renderer/TextureTable.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr nvrhi::Format c_EnvironmentFormat = nvrhi::Format::RGBA16_FLOAT;

		constexpr uint32_t c_EnvironmentCubeSize = 512;
		constexpr uint32_t c_IrradianceSize = 32;
		// The prefiltered sky's size per face is the quality's (RendererQualitySettings::EnvironmentResolution).
		constexpr uint32_t c_PrefilteredMipCount = 6; // Roughness 0, 0.2, ... 1.0
		// FilterEnvironmentStep: the cube's levels, the irradiance, then each prefiltered level.
		constexpr uint32_t c_EnvironmentFilterSteps = 2 + c_PrefilteredMipCount;
		static_assert(SceneRenderer::c_AtmosphereRefreshSteps == 6 + c_EnvironmentFilterSteps);
		constexpr uint32_t c_IrradianceSamples = 256;
		constexpr uint32_t c_BRDFLutSize = 128;
		constexpr uint32_t c_BRDFLutSamples = 512;

		// The sun's shadow cascades: the smallest size SceneRendererSpecification::MaxShadowMapSize limits them to, and the
		// smallest an allocation that failed falls back to (smaller ones fail as the size asked for).
		constexpr uint32_t c_MinShadowMapSizeLimit = 256;
		constexpr uint32_t c_MinFallbackShadowMapSize = 1024;

		// Where a scene vertex attribute lives in the mesh's three vertex buffers: positions, MeshVertexAttributes and the
		// skin stream (MeshSkinVertex: four joint indices and four weights in 1/65535ths).
		nvrhi::VertexAttributeDesc GetVertexAttributeDesc(SceneVertexAttribute attribute)
		{
			switch (attribute)
			{
				case SceneVertexAttribute::Position:
					return nvrhi::VertexAttributeDesc().setName("POSITION").setFormat(nvrhi::Format::RGB32_FLOAT).setBufferIndex(0).setOffset(0)
						.setElementStride(sizeof(glm::vec3));
				case SceneVertexAttribute::Normal:
					return nvrhi::VertexAttributeDesc().setName("NORMAL").setFormat(nvrhi::Format::RGB32_FLOAT).setBufferIndex(1)
						.setOffset(offsetof(MeshVertexAttributes, Normal)).setElementStride(sizeof(MeshVertexAttributes));
				case SceneVertexAttribute::Tangent:
					return nvrhi::VertexAttributeDesc().setName("TANGENT").setFormat(nvrhi::Format::RGBA32_FLOAT).setBufferIndex(1)
						.setOffset(offsetof(MeshVertexAttributes, Tangent)).setElementStride(sizeof(MeshVertexAttributes));
				case SceneVertexAttribute::TexCoord:
					return nvrhi::VertexAttributeDesc().setName("TEXCOORD").setFormat(nvrhi::Format::RG32_FLOAT).setBufferIndex(1)
						.setOffset(offsetof(MeshVertexAttributes, TexCoord)).setElementStride(sizeof(MeshVertexAttributes));
				case SceneVertexAttribute::Joints:
					return nvrhi::VertexAttributeDesc().setName("JOINTS").setFormat(nvrhi::Format::RGBA16_UINT).setBufferIndex(2)
						.setOffset(offsetof(MeshSkinVertex, Joints)).setElementStride(sizeof(MeshSkinVertex));
				case SceneVertexAttribute::Weights:
					return nvrhi::VertexAttributeDesc().setName("WEIGHTS").setFormat(nvrhi::Format::RGBA16_UNORM).setBufferIndex(2)
						.setOffset(offsetof(MeshSkinVertex, Weights)).setElementStride(sizeof(MeshSkinVertex));
			}
			ST_CORE_ASSERT(false, "Unknown scene vertex attribute {}", static_cast<int>(attribute));
			return {};
		}

		// Light clusters: grid limits and the largest cluster buffer the renderer allocates.
		constexpr uint32_t c_MaxClusterGridSize = 64;
		constexpr uint32_t c_MaxLightsPerCluster = 1024;
		constexpr uint64_t c_MaxClusterBufferSize = 256ull * 1024 * 1024;
		constexpr uint32_t c_ClusterThreadGroupSize = 64; // Scene/LightClusters.comp
		// View depth where the last depth slice ends: it also holds everything beyond the camera's far distance.
		constexpr float c_ClusterDepthEnd = 1.0e30f;

		// Rasterizer depth bias of the shadow pass (reversed-Z: negative values push depth away from the light). The
		// constant part is in units of the depth format's resolution, the slope part scales the depth slope per texel.
		constexpr int c_ShadowDepthBias = -16;
		constexpr float c_ShadowSlopeDepthBias = -1.5f;

		// Elevation and azimuth (from +X toward +Z), in degrees, of SceneRenderer::GetDefaultSunDirection.
		constexpr float c_DefaultSunElevation = 45.0f;
		constexpr float c_DefaultSunAzimuth = 37.0f;
		// Of SceneRenderer::GetPreviewSunDirection: the top, +X and +Z faces of a box get 0.82, 0.54 and 0.20 of the
		// sunlight, different enough to tell them apart after tone mapping, which compresses bright values.
		constexpr float c_PreviewSunElevation = 55.0f;
		constexpr float c_PreviewSunAzimuth = 20.0f;

		glm::vec3 DirectionFromAngles(float elevationDegrees, float azimuthDegrees)
		{
			const float elevation = glm::radians(elevationDegrees);
			const float azimuth = glm::radians(azimuthDegrees);
			return glm::vec3(std::cos(elevation) * std::cos(azimuth), std::sin(elevation), std::cos(elevation) * std::sin(azimuth));
		}

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// A color of the procedural sky as the shader may use it: finite, not negative, within half-float range.
		glm::vec4 SanitizeRadiance(const glm::vec3& color)
		{
			return glm::vec4(IsFinite(color) ? glm::clamp(color, glm::vec3(0.0f), glm::vec3(65000.0f)) : glm::vec3(0.0f), 0.0f);
		}

		uint32_t MipCountFor(uint32_t size)
		{
			uint32_t count = 1;
			while (size > 1)
			{
				size >>= 1;
				count++;
			}
			return count;
		}

		uint32_t DispatchGroups(uint32_t size)
		{
			return (size + 7) / 8;
		}

		float SRGBToLinear(float value)
		{
			return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
		}

		template<typename Component>
		bool HasActiveComponent(Scene& scene)
		{
			for (auto [entity, component, world] : scene.GetRegistry().view<Component, WorldTransformComponent>().each())
			{
				if (world.ActiveInHierarchy)
					return true;
			}
			return false;
		}

	}

	glm::vec3 SceneRenderer::GetDefaultSunDirection()
	{
		return DirectionFromAngles(c_DefaultSunElevation, c_DefaultSunAzimuth);
	}

	glm::vec3 SceneRenderer::GetPreviewSunDirection()
	{
		return DirectionFromAngles(c_PreviewSunElevation, c_PreviewSunAzimuth);
	}

	bool SceneRenderer::NeedsPreviewLighting(Scene& scene)
	{
		// Any light means the scene is lit the way it is meant to be, a night scene lit by a torch as well as a day, a room lit
		// by its ceiling panels too.
		return !HasActiveComponent<DirectionalLightComponent>(scene) && !HasActiveComponent<SkyLightComponent>(scene)
			&& !HasActiveComponent<PointLightComponent>(scene) && !HasActiveComponent<SpotLightComponent>(scene)
			&& !HasActiveComponent<RectLightComponent>(scene);
	}

	bool SceneRenderer::UsesPreviewLighting(Scene& scene, const SceneRenderOptions& options)
	{
		if (!options.PreviewEnvironment)
			return false;
		if (options.PreviewWhatIsMissing)
			return !HasActiveComponent<DirectionalLightComponent>(scene) || !HasActiveComponent<SkyLightComponent>(scene);
		return NeedsPreviewLighting(scene);
	}

	SceneCamera SceneCamera::FromEntity(const Scene& scene, Entity entity, float aspectRatio)
	{
		SceneCamera camera;
		if (!entity || !entity.HasComponent<CameraComponent>())
			return camera;

		const CameraComponent& component = entity.GetComponent<CameraComponent>();
		glm::vec3 translation(0.0f);
		glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 scale(1.0f);
		// Where the camera is drawn (between fixed steps while it rides what they move): callers build the camera before the
		// frame's render scene sync, so the on-demand GetDrawnTransform, not the previous frame's cached matrix.
		Math::DecomposeTransform(scene.GetDrawnTransform(entity), translation, rotation, scale);

		// Scale never distorts the view: the camera uses only the position and orientation of its entity.
		camera.View = glm::inverse(glm::translate(glm::mat4(1.0f), translation) * glm::mat4_cast(rotation));
		camera.Projection = component.GetProjection(aspectRatio);
		camera.Position = translation;
		camera.Orthographic = component.Projection == ProjectionType::Orthographic;
		camera.Near = component.GetNearClip();
		camera.Far = camera.Orthographic ? component.OrthographicFar : component.PerspectiveFar;
		camera.VerticalFOV = camera.Orthographic ? component.OrthographicSize : glm::radians(component.PerspectiveFOV);
		camera.ClearColor = component.ClearColor;
		return camera;
	}

	nvrhi::TextureHandle SceneRenderer::CreateRenderTarget(nvrhi::IDevice* device, uint32_t width, uint32_t height, nvrhi::Format format, const std::string& name, bool depth)
	{
		nvrhi::TextureDesc desc;
		desc.width = width;
		desc.height = height;
		desc.format = format;
		desc.debugName = name;
		desc.isRenderTarget = true;
		desc.initialState = depth ? nvrhi::ResourceStates::DepthWrite : nvrhi::ResourceStates::RenderTarget;
		desc.keepInitialState = true;
		return device->createTexture(desc);
	}

	nvrhi::ComputePipelineHandle SceneRenderer::CreateComputePipeline(const char* shader, nvrhi::IBindingLayout* layout)
	{
		nvrhi::ComputePipelineDesc desc;
		desc.CS = Renderer::GetShaderLibrary().Get(shader);
		desc.bindingLayouts = { layout };
		ST_CORE_VERIFY(desc.CS, "SceneRenderer: shader {} is missing", shader);
		return Renderer::GetPipelines().GetComputePipeline(desc);
	}

	void SceneRenderer::AddComputePipeline(PipelineRequests& pipelines, const char* shader, nvrhi::IBindingLayout* layout, nvrhi::ComputePipelineHandle& outPipeline)
	{
		nvrhi::ComputePipelineDesc desc;
		desc.CS = Renderer::GetShaderLibrary().Get(shader);
		desc.bindingLayouts = { layout };
		if (desc.CS && layout)
			pipelines.Add(desc, outPipeline);
		else
			pipelines.AddMissing(); // The shader library reported the shader; whether the renderer does without is the caller's to say
	}

	SceneRendererSpecification SceneRendererSpecification::ForThumbnails()
	{
		SceneRendererSpecification specification;
		specification.DebugName = "Thumbnails";
		specification.EntityIDs = false;
		specification.PrefetchDistance = 0.0f;
		// Thumbnails wait for their textures' levels and show them at once, and draw their levels of detail as they are.
		specification.FadeTextureLevels = false;
		specification.FadeLevelsOfDetail = false;
		// Thumbnails are single frames of one scene after another: a scene with temporal anti-aliasing draws with FXAA, and
		// every shadow view of every shadowed point and spot light is drawn in the frame (into a smaller atlas).
		specification.TemporalAntiAliasing = false;
		specification.SpreadLightingUpdates = false;
		// A thumbnail's few objects are culled and drawn by the CPU, which draws the same pixels: the GPU-driven path's fixed
		// costs per frame (its culling dispatches, the occlusion pyramid, the counters' readbacks) and per scene (its culling
		// binding set) buy nothing for a scene this small, and every thumbnail is a new scene.
		specification.GPUDriven = GPUDrivenMode::Off;
		RendererQualitySettings& quality = specification.Quality;
		quality = RendererQuality::GetPreset(RendererQualityPreset::Medium);
		quality.Preset = RendererQualityPreset::Custom;
		quality.ShadowResolution = ShadowMapResolution::Size1024;
		quality.ShadowCascades = 1;
		quality.LocalShadowAtlasSize = 2048;
		return specification;
	}

	SceneRendererSpecification SceneRendererSpecification::ForBake()
	{
		// No entity IDs, temporal anti-aliasing or texture streaming (a bake waits for every level), every shadow view and
		// probe conversion in its first frame, no fades, Strata 0.6.0's cascades (a bake's views are single frames).
		SceneRendererSpecification specification;
		specification.DebugName = "ProbeBake";
		specification.EntityIDs = false;
		specification.TemporalAntiAliasing = false;
		specification.TextureStreaming = false;
		specification.SpreadLightingUpdates = false;
		specification.FadeTextureLevels = false;
		specification.FadeLevelsOfDetail = false;
		RendererQualitySettings& quality = specification.Quality;
		quality = RendererQuality::GetPreset(RendererQualityPreset::Medium);
		quality.Preset = RendererQualityPreset::Custom;
		quality.LocalShadowAtlasSize = 2048;
		return specification;
	}

	SceneRenderer::SceneRenderer(const SceneRendererSpecification& specification)
		: m_Specification(specification), m_Errors("SceneRenderer '" + specification.DebugName + "'")
	{
		ST_CORE_VERIFY(Renderer::IsInitialized(), "SceneRenderer requires an initialized renderer");
		m_Device = Renderer::GetDevice();
		CreateResources();
	}

	SceneRenderer::~SceneRenderer()
	{
		if (!m_SubmittedWorkDone)
			Renderer::GetGraphicsDevice().WaitForIdle();
	}

	void SceneRenderer::CreateResources()
	{
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		m_MeshVertexShader = shaders.Get("Scene/Mesh.vert");
		m_SkinnedMeshVertexShader = shaders.Get("Scene/MeshSkinned.vert");
		m_SkinnedShadowVertexShader = shaders.Get("Scene/ShadowMeshSkinned.vert");
		m_PrepassPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/DepthPrepass.frag" : "Scene/DepthPrepassNoEntityIDs.frag");
		m_ForwardPixelShader = shaders.Get("Scene/Forward.frag");
		m_ForwardTransparentPixelShader = shaders.Get("Scene/ForwardTransparent.frag");
		m_GlassPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlass.frag" : "Scene/ForwardGlassNoEntityIDs.frag");
		m_ForwardAreaPixelShader = shaders.Get("Scene/ForwardAreaLights.frag");
		m_ForwardTransparentAreaPixelShader = shaders.Get("Scene/ForwardTransparentAreaLights.frag");
		m_GlassAreaPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassAreaLights.frag" : "Scene/ForwardGlassNoEntityIDsAreaLights.frag");
		m_ForwardFieldPixelShader = shaders.Get("Scene/ForwardField.frag");
		m_ForwardTransparentFieldPixelShader = shaders.Get("Scene/ForwardTransparentField.frag");
		m_GlassFieldPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassField.frag" : "Scene/ForwardGlassNoEntityIDsField.frag");
		m_ForwardAreaFieldPixelShader = shaders.Get("Scene/ForwardAreaLightsField.frag");
		m_ForwardTransparentAreaFieldPixelShader = shaders.Get("Scene/ForwardTransparentAreaLightsField.frag");
		m_GlassAreaFieldPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassAreaLightsField.frag"
			: "Scene/ForwardGlassNoEntityIDsAreaLightsField.frag");
		m_ForwardFieldNearPixelShader = shaders.Get("Scene/ForwardFieldNear.frag");
		m_ForwardTransparentFieldNearPixelShader = shaders.Get("Scene/ForwardTransparentFieldNear.frag");
		m_GlassFieldNearPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassFieldNear.frag" : "Scene/ForwardGlassNoEntityIDsFieldNear.frag");
		m_ForwardAreaFieldNearPixelShader = shaders.Get("Scene/ForwardAreaLightsFieldNear.frag");
		m_ForwardTransparentAreaFieldNearPixelShader = shaders.Get("Scene/ForwardTransparentAreaLightsFieldNear.frag");
		m_GlassAreaFieldNearPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassAreaLightsFieldNear.frag"
			: "Scene/ForwardGlassNoEntityIDsAreaLightsFieldNear.frag");
		m_ForwardDecalsPixelShader = shaders.Get("Scene/ForwardDecals.frag");
		m_ForwardFieldDecalsPixelShader = shaders.Get("Scene/ForwardFieldDecals.frag");
		m_ForwardFieldNearDecalsPixelShader = shaders.Get("Scene/ForwardFieldNearDecals.frag");
		m_ForwardAreaDecalsPixelShader = shaders.Get("Scene/ForwardAreaLightsDecals.frag");
		m_ForwardAreaFieldDecalsPixelShader = shaders.Get("Scene/ForwardAreaLightsFieldDecals.frag");
		m_ForwardAreaFieldNearDecalsPixelShader = shaders.Get("Scene/ForwardAreaLightsFieldNearDecals.frag");
		m_FullscreenVertexShader = shaders.Get("PostProcess/Fullscreen.vert");
		m_TonemapPixelShader = shaders.Get("PostProcess/Tonemap.frag");
		m_SkyboxPixelShader = shaders.Get("Scene/Skybox.frag");
		m_AtmosphereSkyboxPixelShader = shaders.Get("Scene/SkyboxAtmosphere.frag");
		m_ShadowVertexShader = shaders.Get("Scene/ShadowMesh.vert");
		m_ShadowMaskPixelShader = shaders.Get("Scene/ShadowMask.frag");
		m_FXAAPixelShader = shaders.Get(m_Specification.FXAASubpixel == SceneRendererSpecification::c_WideFXAASubpixel ? "PostProcess/FXAAWideSubpixel.frag"
			: "PostProcess/FXAA.frag");
		m_MorphologicalEdgesShader = shaders.Get("PostProcess/MorphologicalEdges.frag");
		m_MorphologicalWeightsShader = shaders.Get("PostProcess/MorphologicalWeights.frag");
		m_MorphologicalBlendShader = shaders.Get("PostProcess/MorphologicalBlend.frag");
		m_SelectionMaskPixelShader = shaders.Get("Scene/SelectionMask.frag");
		m_LocalShadowVertexShader = shaders.Get("Scene/LocalShadowMesh.vert");
		m_SkinnedLocalShadowVertexShader = shaders.Get("Scene/LocalShadowMeshSkinned.vert");
		ST_CORE_VERIFY(m_MeshVertexShader && m_PrepassPixelShader && m_ForwardPixelShader && m_ForwardTransparentPixelShader && m_GlassPixelShader
			&& m_ForwardAreaPixelShader && m_ForwardTransparentAreaPixelShader && m_GlassAreaPixelShader && m_FullscreenVertexShader
			&& m_TonemapPixelShader && m_SkyboxPixelShader && m_AtmosphereSkyboxPixelShader && m_ShadowVertexShader && m_ShadowMaskPixelShader && m_FXAAPixelShader && m_SkinnedMeshVertexShader
			&& m_SkinnedShadowVertexShader && m_SelectionMaskPixelShader && m_LocalShadowVertexShader && m_SkinnedLocalShadowVertexShader && m_MorphologicalEdgesShader
			&& m_MorphologicalWeightsShader && m_MorphologicalBlendShader && m_ForwardFieldPixelShader && m_ForwardTransparentFieldPixelShader
			&& m_GlassFieldPixelShader && m_ForwardAreaFieldPixelShader && m_ForwardTransparentAreaFieldPixelShader && m_GlassAreaFieldPixelShader
			&& m_ForwardFieldNearPixelShader && m_ForwardTransparentFieldNearPixelShader && m_GlassFieldNearPixelShader && m_ForwardAreaFieldNearPixelShader
			&& m_ForwardTransparentAreaFieldNearPixelShader && m_GlassAreaFieldNearPixelShader && m_ForwardDecalsPixelShader && m_ForwardFieldDecalsPixelShader
			&& m_ForwardFieldNearDecalsPixelShader && m_ForwardAreaDecalsPixelShader && m_ForwardAreaFieldDecalsPixelShader && m_ForwardAreaFieldNearDecalsPixelShader,
			"SceneRenderer shaders are missing");

		// The knobs within their ranges: cascades 1 to 4, the local shadows' atlas a power of two from 512 to 8192, at most
		// RenderData::c_MaxShadowedLocalLights shadowed lights.
		m_Specification.Quality = RendererQuality::Clamp(m_Specification.Quality);
		// The cascades' size for an empty viewport (below 1440 rows); the first resize resolves it for its rows.
		m_RequestedShadowMapSize = ResolveShadowMapSize(m_Specification.Quality);
		m_ShadowMapSize = m_RequestedShadowMapSize;
		m_Specification.MaxLights = std::max(m_Specification.MaxLights, 1u);
		m_LocalShadowAllocator.Reset(m_Specification.Quality.LocalShadowAtlasSize, 128);
		glm::uvec3& grid = m_Specification.LightClusterGrid;
		grid = glm::clamp(grid, glm::uvec3(1), glm::uvec3(c_MaxClusterGridSize));
		m_Specification.MaxLightsPerCluster = std::clamp(m_Specification.MaxLightsPerCluster, 1u, c_MaxLightsPerCluster);
		const uint64_t clusterCount = static_cast<uint64_t>(grid.x) * grid.y * grid.z;
		const uint64_t maxLightsPerCluster = c_MaxClusterBufferSize / (clusterCount * sizeof(uint32_t)) - 1;
		if (m_Specification.MaxLightsPerCluster > maxLightsPerCluster)
		{
			ST_CORE_WARN("SceneRenderer '{}': {} lights per cluster exceed the cluster memory limit; using {}", m_Specification.DebugName,
				m_Specification.MaxLightsPerCluster, maxLightsPerCluster);
			m_Specification.MaxLightsPerCluster = static_cast<uint32_t>(maxLightsPerCluster);
		}

		// The scene's input layouts, each exactly what its vertex shaders read (SceneVertexLayouts.h; shadow passes read
		// position, UV and the skin only). Draws still bind all three vertex buffers; a layout may leave one unread. A shader
		// of each layout, in SceneVertexLayout's order, for GetInputLayout.
		const nvrhi::ShaderHandle layoutShaders[c_SceneVertexLayoutCount] = { m_MeshVertexShader, m_SkinnedMeshVertexShader, m_ShadowVertexShader,
			m_SkinnedShadowVertexShader };
		for (size_t layout = 0; layout < c_SceneVertexLayoutCount; layout++)
		{
			std::vector<nvrhi::VertexAttributeDesc> attributes;
			for (SceneVertexAttribute attribute : GetSceneVertexAttributes(static_cast<SceneVertexLayout>(layout)))
				attributes.push_back(GetVertexAttributeDesc(attribute));
			m_SceneInputLayouts[layout] = Renderer::GetPipelines().GetInputLayout(attributes, layoutShaders[layout]);
		}

		nvrhi::BindingLayoutDesc sceneLayout;
		sceneLayout.visibility = nvrhi::ShaderType::All;
		sceneLayout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			// Global illumination's field and voxel levels as the forward pass reads them (RenderData::GIFieldConstants; b1 and
			// b2 belong to the shadow passes' and the GI's push constants).
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(3),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2),
			nvrhi::BindingLayoutItem::Texture_SRV(3),
			nvrhi::BindingLayoutItem::Texture_SRV(4),
			nvrhi::BindingLayoutItem::Texture_SRV(5),
			nvrhi::BindingLayoutItem::Texture_SRV(6),
			nvrhi::BindingLayoutItem::Texture_SRV(7),
			nvrhi::BindingLayoutItem::Texture_SRV(8),            // The local shadows' atlas
			nvrhi::BindingLayoutItem::Texture_SRV(9),            // The reflection probes' cube array (Include/ReflectionProbes.slang)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(10),  // The reflection probes (RenderData::ReflectionProbeBuffer)
			nvrhi::BindingLayoutItem::Texture_SRV(53),           // The reflection probes' irradiance cubes (Include/ReflectionProbes.slang)
			nvrhi::BindingLayoutItem::Texture_SRV(11),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(12),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(13),  // The shadowed point and spot lights (RenderData::LocalShadowData)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(14),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(15), // Joint matrices (only the skinned vertex shaders read them)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(16), // The texture table (material data names textures by its indices)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(17), // The shadow cascades (Scene/CascadeFit.comp)
			nvrhi::BindingLayoutItem::Texture_SRV(18),          // Screen-space reflections (Scene/Forward.frag)
			nvrhi::BindingLayoutItem::Texture_SRV(19),          // The scene-color copy glass reads (Scene/ForwardGlass.frag)
			// The motion history's instances and joint matrices (SceneRenderOptions::MotionVectors): the previous frame's.
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(20),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(21),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(23), // The planes the frame shows (RenderData::PlanarSurfaceBuffer, Scene/Forward.frag)
			nvrhi::BindingLayoutItem::Texture_SRV(27),          // The atmosphere's sky-view table (Include/Atmosphere.slang)
			nvrhi::BindingLayoutItem::Texture_SRV(28),          // The sun's screen-space shadow mask (Scene/Forward.frag)
			nvrhi::BindingLayoutItem::Texture_SRV(29),          // Aerial perspective's volume (Include/AerialPerspective.slang)
			nvrhi::BindingLayoutItem::Texture_SRV(32),          // The sun shadow cascades' depth ranges (Include/Shadows.slang)
			nvrhi::BindingLayoutItem::Texture_SRV(33),          // The blue-noise tile (Include/Shadows.slang)
			// Global illumination (Include/GIField.slang): its field's harmonics, its probes' validity, voxel levels 0-2, the probes'
			// depth moments and the field's ambient cubes; the black 3D textures in frames without GI.
			nvrhi::BindingLayoutItem::Texture_SRV(35),
			nvrhi::BindingLayoutItem::Texture_SRV(37),
			nvrhi::BindingLayoutItem::Texture_SRV(38),
			nvrhi::BindingLayoutItem::Texture_SRV(39),
			nvrhi::BindingLayoutItem::Texture_SRV(40),
			nvrhi::BindingLayoutItem::Texture_SRV(54),
			nvrhi::BindingLayoutItem::Texture_SRV(55),
			nvrhi::BindingLayoutItem::Texture_SRV(56),          // The rect lights' LTC table (Renderer::GetAreaLightTable)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(57), // The lights' faces (RenderData::LightShape, parallel to SRV 2)
			nvrhi::BindingLayoutItem::Texture_SRV(58),          // The local shadow atlas's depth ranges (Include/LocalShadows.slang)
			nvrhi::BindingLayoutItem::Texture_SRV(59),          // The rect lights' screen-space shadow masks (Scene/Forward.frag)
			nvrhi::BindingLayoutItem::Texture_SRV(60),          // The rect lights' back faces (Include/AreaShadows.slang)
			// The GI's near probes (Include/GIField.slang): their harmonics, ambient cubes, validity and depth moments.
			nvrhi::BindingLayoutItem::Texture_SRV(61),
			nvrhi::BindingLayoutItem::Texture_SRV(62),
			nvrhi::BindingLayoutItem::Texture_SRV(63),
			nvrhi::BindingLayoutItem::Texture_SRV(64),
			nvrhi::BindingLayoutItem::Texture_SRV(65), // The GI's never-black floor: cascade 0's probe bounds (Include/GIField.slang)
			// What materials need of the view: camera offsets and ripples (Include/Ripples.slang's u_MaterialViews)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(66),
			// The frame's decals and their lists per light cluster (Include/Decals.slang; the decal forms of the opaque pass)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(67),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(68),
			nvrhi::BindingLayoutItem::Texture_SRV(85), // The sun shadow cascades' second depth texture (Include/Shadows.slang; its first is 7)
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(86), // The scene's rooms (RenderData::RoomBuffer, Include/Rooms.slang)
			nvrhi::BindingLayoutItem::Texture_SRV(89), // The room probes' light by place (Include/ReflectionProbes.slang)
			nvrhi::BindingLayoutItem::Sampler(0).setSize(RenderData::c_SamplerCount),
			nvrhi::BindingLayoutItem::Sampler(8),
			nvrhi::BindingLayoutItem::Sampler(9),
			nvrhi::BindingLayoutItem::Sampler(10)
		};
		m_SceneBindingLayout = Renderer::GetPipelines().GetBindingLayout(sceneLayout);

		nvrhi::BindingLayoutDesc shadowPushLayout;
		shadowPushLayout.visibility = nvrhi::ShaderType::Vertex;
		// Slot 1: register b0 belongs to the frame constants of the scene layout.
		shadowPushLayout.bindings = { nvrhi::BindingLayoutItem::PushConstants(1, sizeof(uint32_t)) };
		m_ShadowPushLayout = Renderer::GetPipelines().GetBindingLayout(shadowPushLayout);
		nvrhi::BindingSetDesc shadowPushSet;
		shadowPushSet.bindings = { nvrhi::BindingSetItem::PushConstants(1, sizeof(uint32_t)) };
		m_ShadowPushBindingSet = m_Device->createBindingSet(shadowPushSet, m_ShadowPushLayout);

		// Material samplers, indexed by TextureFilter * 3 + TextureWrap.
		for (TextureFilter filter : { TextureFilter::Linear, TextureFilter::Nearest })
		{
			for (nvrhi::SamplerAddressMode wrap : { nvrhi::SamplerAddressMode::Wrap, nvrhi::SamplerAddressMode::Clamp, nvrhi::SamplerAddressMode::Mirror })
			{
				nvrhi::SamplerDesc desc;
				desc.setAllAddressModes(wrap);
				desc.setAllFilters(filter == TextureFilter::Linear);
				if (filter == TextureFilter::Linear)
					desc.setMaxAnisotropy(16.0f);
				m_MaterialSamplers.push_back(m_Device->createSampler(desc));
				ST_CORE_VERIFY(m_MaterialSamplers.back(), "SceneRenderer: failed to create a material sampler");
			}
		}
		nvrhi::SamplerDesc pointDesc;
		pointDesc.setAllFilters(false).setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
		m_PointClampSampler = m_Device->createSampler(pointDesc);
		nvrhi::SamplerDesc linearClampDesc;
		linearClampDesc.setAllFilters(true).setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
		m_LinearClampSampler = m_Device->createSampler(linearClampDesc);
		// Equirectangular maps wrap around horizontally but not across the poles.
		nvrhi::SamplerDesc equirectDesc;
		equirectDesc.setAllFilters(true).setAddressU(nvrhi::SamplerAddressMode::Wrap).setAddressV(nvrhi::SamplerAddressMode::Clamp)
			.setAddressW(nvrhi::SamplerAddressMode::Clamp);
		m_EquirectSampler = m_Device->createSampler(equirectDesc);
		nvrhi::SamplerDesc compareDesc;
		compareDesc.setAllFilters(true).setAllAddressModes(nvrhi::SamplerAddressMode::Clamp).setReductionType(nvrhi::SamplerReductionType::Comparison);
		m_ShadowCompareSampler = m_Device->createSampler(compareDesc);

		nvrhi::TextureDesc dummyShadowDesc;
		dummyShadowDesc.width = 1;
		dummyShadowDesc.height = 1;
		dummyShadowDesc.arraySize = RenderData::c_MaxCascades;
		dummyShadowDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
		dummyShadowDesc.format = nvrhi::Format::D32;
		dummyShadowDesc.isRenderTarget = true;
		dummyShadowDesc.debugName = m_Specification.DebugName + ".NoShadows";
		dummyShadowDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		dummyShadowDesc.keepInitialState = true;
		m_DummyShadowMap = m_Device->createTexture(dummyShadowDesc);
		// The cascades' depth ranges while no shadows are rendered (never read then).
		nvrhi::TextureDesc dummyRangesDesc;
		dummyRangesDesc.arraySize = RenderData::c_MaxCascades;
		dummyRangesDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
		dummyRangesDesc.format = nvrhi::Format::R32_UINT;
		dummyRangesDesc.debugName = m_Specification.DebugName + ".NoShadowRanges";
		dummyRangesDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		dummyRangesDesc.keepInitialState = true;
		m_DummyShadowRanges = m_Device->createTexture(dummyRangesDesc);
		nvrhi::TextureDesc dummyAtlasDesc = dummyShadowDesc;
		dummyAtlasDesc.arraySize = 1;
		dummyAtlasDesc.dimension = nvrhi::TextureDimension::Texture2D;
		dummyAtlasDesc.debugName = m_Specification.DebugName + ".NoLocalShadows";
		m_DummyLocalShadowAtlas = m_Device->createTexture(dummyAtlasDesc);
		// The rect lights' depth ranges and shadow masks while no rect light casts a shadow (never read then).
		nvrhi::TextureDesc dummyLocalRangesDesc;
		dummyLocalRangesDesc.format = nvrhi::Format::R32_UINT;
		dummyLocalRangesDesc.debugName = m_Specification.DebugName + ".NoLocalShadowRanges";
		dummyLocalRangesDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		dummyLocalRangesDesc.keepInitialState = true;
		m_DummyLocalShadowRanges = m_Device->createTexture(dummyLocalRangesDesc);
		nvrhi::TextureDesc dummyMasksDesc;
		dummyMasksDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
		dummyMasksDesc.format = nvrhi::Format::R8_UNORM;
		dummyMasksDesc.debugName = m_Specification.DebugName + ".NoAreaShadowMasks";
		dummyMasksDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		dummyMasksDesc.keepInitialState = true;
		m_DummyAreaShadowMasks = m_Device->createTexture(dummyMasksDesc);
		// Sixteen slots to begin with (8 KiB); grown with the frame's shadowed lights (Render).
		m_LocalShadowBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(16 * sizeof(RenderData::LocalShadowData))
			.setStructStride(sizeof(RenderData::LocalShadowData))
			.setInitialState(nvrhi::ResourceStates::ShaderResource)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".LocalShadows"));
		// Fixed size: the frame's list (zero probes until a frame has some).
		m_ReflectionProbeBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::ReflectionProbeBuffer))
			.setStructStride(sizeof(glm::vec4))
			.setInitialState(nvrhi::ResourceStates::ShaderResource)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".ReflectionProbes"));
		m_RoomBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::RoomBuffer))
			.setStructStride(sizeof(glm::vec4))
			.setInitialState(nvrhi::ResourceStates::ShaderResource)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".Rooms"));

		m_FrameConstantBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::FrameConstants))
			.setIsConstantBuffer(true)
			.setIsVolatile(true)
			.setMaxVersions(c_FrameConstantVersions)
			.setDebugName(m_Specification.DebugName + ".FrameConstants"));
		// The GI field's constants are written by every frame after its FrameConstants, and again by a frame whose GI could not be
		// recorded (the field switched off for its draws): at most c_MaxGIFieldConstantWrites a frame. ReserveFrameConstantVersions
		// starts a frame only while the frames in flight leave room for c_MaxFrameConstantWrites more FrameConstants versions, so
		// at most c_FrameConstantVersions - c_MaxFrameConstantWrites + 1 frames hold versions of this buffer, each that many.
		constexpr uint32_t c_MaxGIFieldConstantWrites = 2;
		constexpr uint32_t c_GIFieldConstantVersions = c_MaxGIFieldConstantWrites * (c_FrameConstantVersions - c_MaxFrameConstantWrites + 1);
		static_assert(c_MaxFrameConstantWrites >= 1, "every frame that writes the GI field's constants holds a FrameConstants version");
		m_GIFieldConstantBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::GIFieldConstants))
			.setIsConstantBuffer(true)
			.setIsVolatile(true)
			.setMaxVersions(c_GIFieldConstantVersions)
			.setDebugName(m_Specification.DebugName + ".GIFieldConstants"));

		bool recreated = false;
		const bool buffersCreated = EnsureBufferCapacity(m_DrawListBuffer, 1024, sizeof(uint32_t), "DrawList", recreated)
			&& EnsureBufferCapacity(m_LightBuffer, 64, sizeof(RenderData::LightData), "Lights", recreated, BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_LightShapeBuffer, 64, sizeof(RenderData::LightShape), "LightShapes", recreated, BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_LightBoundsBuffer, 64, sizeof(RenderData::LightBounds), "LightBounds", recreated, BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_LightCountBuffer, 1, sizeof(uint32_t), "LightCount", recreated, BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_DecalBuffer, 1, sizeof(RenderData::DecalData), "Decals", recreated)
			&& EnsureBufferCapacity(m_DecalBoundsBuffer, 1, sizeof(RenderData::DecalBounds), "DecalBounds", recreated)
			&& EnsureBufferCapacity(m_DecalClusterBuffer, 1, sizeof(uint32_t), "DecalClusters", recreated, BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_ShadowDecalClusterBuffer, 1, sizeof(uint32_t), "ShadowDecalClusters", recreated)
			&& EnsureBufferCapacity(m_ShadowDrawListBuffer, 1024, sizeof(uint32_t), "ShadowDrawList", recreated);
		ST_CORE_VERIFY(buffersCreated, "SceneRenderer: failed to create the scene buffers");

		m_ClusterBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(clusterCount * (m_Specification.MaxLightsPerCluster + 1) * sizeof(uint32_t))
			.setStructStride(sizeof(uint32_t))
			.setCanHaveUAVs(true)
			.setInitialState(nvrhi::ResourceStates::ShaderResource)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".LightClusters"));
		nvrhi::BindingLayoutDesc clusterLayout;
		clusterLayout.visibility = nvrhi::ShaderType::Compute;
		clusterLayout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(13),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(21),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0)
		};
		m_ClusterBindingLayout = Renderer::GetPipelines().GetBindingLayout(clusterLayout);
		nvrhi::BindingLayoutDesc decalClusterLayout;
		decalClusterLayout.visibility = nvrhi::ShaderType::Compute;
		decalClusterLayout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(13),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0)
		};
		m_DecalClusterBindingLayout = Renderer::GetPipelines().GetBindingLayout(decalClusterLayout);

		m_CommandList = m_Device->createCommandList();
		// Every pipeline a frame may need whatever its scene holds, compiled together at the end of this function.
		PipelineRequests pipelines;
		CreateAmbientOcclusionResources(pipelines);
		AddComputePipeline(pipelines, "Scene/LightClusters.comp", m_ClusterBindingLayout, m_ClusterPipeline);
		AddComputePipeline(pipelines, "Scene/DecalClusters.comp", m_DecalClusterBindingLayout, m_DecalClusterPipeline);

		// The shadow cascades, fitted on the GPU (both paths), and what the fit reads.
		m_CascadeBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(RenderData::c_MaxCascades * sizeof(RenderData::CascadeData))
			.setStructStride(sizeof(RenderData::CascadeData))
			.setCanHaveUAVs(true)
			.setInitialState(nvrhi::ResourceStates::ShaderResource)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".Cascades"));
		m_CasterDepthBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(RenderData::c_MaxCascades * sizeof(uint32_t))
			.setStructStride(sizeof(uint32_t))
			.setCanHaveUAVs(true)
			.setInitialState(nvrhi::ResourceStates::ShaderResource)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".CasterDepths"));
		m_CascadeFitConstantBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::CascadeFitConstants))
			.setIsConstantBuffer(true)
			.setInitialState(nvrhi::ResourceStates::ConstantBuffer)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".CascadeFit"));
		nvrhi::BindingLayoutDesc fitLayout;
		fitLayout.visibility = nvrhi::ShaderType::Compute;
		fitLayout.bindings = {
			nvrhi::BindingLayoutItem::ConstantBuffer(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1)
		};
		m_CascadeFitBindingLayout = Renderer::GetPipelines().GetBindingLayout(fitLayout);
		AddComputePipeline(pipelines, "Scene/CascadeFit.comp", m_CascadeFitBindingLayout, m_CascadeFitPipeline);
		nvrhi::BindingSetDesc fitSet;
		fitSet.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, m_CascadeFitConstantBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_CasterDepthBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_CascadeBuffer)
		};
		m_CascadeFitBindingSet = m_Device->createBindingSet(fitSet, m_CascadeFitBindingLayout);
		ST_CORE_VERIFY(m_CascadeBuffer && m_CasterDepthBuffer && m_CascadeFitConstantBuffer && m_CascadeFitBindingSet,
			"SceneRenderer: failed to create the shadow cascades' resources");
		CreateCullResources(pipelines);
		CreateLightCullResources(pipelines);
		CreatePostResources(pipelines);

		// Temporal anti-aliasing's resolve: the frame constants and the linear clamp sampler at the scene set's slots, its images
		// above them (PostProcess/TAA.comp).
		nvrhi::BindingLayoutDesc temporalLayout;
		temporalLayout.visibility = nvrhi::ShaderType::Compute;
		temporalLayout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::Texture_SRV(22),
			nvrhi::BindingLayoutItem::Texture_SRV(23),
			nvrhi::BindingLayoutItem::Texture_SRV(24),
			nvrhi::BindingLayoutItem::Texture_SRV(25),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(26),
			nvrhi::BindingLayoutItem::Texture_SRV(30),
			nvrhi::BindingLayoutItem::Sampler(8),
			nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::TemporalParameters))
		};
		m_TemporalBindingLayout = Renderer::GetPipelines().GetBindingLayout(temporalLayout);
		AddComputePipeline(pipelines, "PostProcess/TAA.comp", m_TemporalBindingLayout, m_TemporalPipeline);
		CreateIBLResources(pipelines);

		// The culling's alone may be missing: the CPU then does their work.
		pipelines.Create(Renderer::GetPipelines());
		FinishCullResources();
		const std::array<nvrhi::IComputePipeline*, 26> needed = { m_GTAOPipeline, m_AODenoisePipeline, m_GTAOLevelsPipeline, m_AODepthPipeline, m_ClusterPipeline,
			m_DecalClusterPipeline, m_CascadeFitPipeline, m_HistogramPipeline, m_ExposurePipeline, m_BloomPipeline, m_LensFlarePipeline, m_MotionBlurTilesPipeline,
			m_MotionBlurNeighborsPipeline, m_MotionBlurPipeline, m_DepthOfFieldPreparePipeline, m_DepthOfFieldTilesPipeline, m_DepthOfFieldDilatePipeline,
			m_DepthOfFieldGatherPipeline, m_DepthOfFieldCompositePipeline, m_TemporalPipeline, m_EquirectToCubePipeline, m_CubeDownsamplePipeline,
			m_ProceduralSkyPipeline, m_IrradiancePipeline, m_PrefilterPipeline, m_BRDFLutPipeline };
		ST_CORE_VERIFY(std::ranges::all_of(needed, [](const nvrhi::IComputePipeline* pipeline) { return pipeline != nullptr; }),
			"SceneRenderer: failed to create the compute pipelines");

		const bool inputLayoutsCreated = std::all_of(m_SceneInputLayouts.begin(), m_SceneInputLayouts.end(),
			[](const nvrhi::InputLayoutHandle& layout) { return layout != nullptr; });
		ST_CORE_VERIFY(inputLayoutsCreated && m_SceneBindingLayout && m_FrameConstantBuffer && m_GIFieldConstantBuffer && m_CommandList && m_ShadowPushBindingSet
			&& m_PointClampSampler && m_LinearClampSampler && m_EquirectSampler && m_ShadowCompareSampler && m_DummyShadowMap && m_DummyShadowRanges && m_DummyLocalShadowAtlas
			&& m_DummyLocalShadowRanges && m_DummyAreaShadowMasks && m_LocalShadowBuffer && m_ReflectionProbeBuffer && m_RoomBuffer && m_ClusterBuffer
			&& m_ClusterBindingLayout && m_TemporalBindingLayout, "SceneRenderer: failed to create GPU resources");
		FillIBLResources();
		CreateOverlayResources();
		m_FontAtlases = CreateScope<FontAtlasCache>();
		m_TextRenderer = CreateScope<TextRenderer>(m_Specification.DebugName, m_FrameConstantBuffer, *m_FontAtlases);
		// Modules above the renderer (the game UI) draw their screen-space overlays through passes they register.
		for (const SceneOverlayRegistry::Entry& entry : SceneOverlayRegistry::GetAll())
		{
			if (Scope<ISceneOverlayPass> pass = entry.Factory(SceneOverlayPassContext { m_Specification.DebugName }))
				m_OverlayPasses.push_back(std::move(pass));
		}
		// Modules above the renderer (particle effects) simulate and draw inside the HDR frame through passes they register.
		for (const SceneEffectRegistry::Entry& entry : SceneEffectRegistry::GetAll())
		{
			if (Scope<ISceneEffectPass> pass = entry.Factory(SceneEffectPassContext { m_Specification.DebugName, m_Device }))
				m_EffectPasses.push_back(std::move(pass));
		}
		m_EffectPassesPrepared.assign(m_EffectPasses.size(), 0);
	}

	void SceneRenderer::CreateIBLResources(PipelineRequests& pipelines)
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings = {
			nvrhi::BindingLayoutItem::Texture_SRV(0),
			nvrhi::BindingLayoutItem::Sampler(0),
			nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::IBLParameters))
		};
		m_IBLBindingLayout = Renderer::GetPipelines().GetBindingLayout(layoutDesc);

		AddComputePipeline(pipelines, "IBL/EquirectToCube.comp", m_IBLBindingLayout, m_EquirectToCubePipeline);
		AddComputePipeline(pipelines, "IBL/CubeDownsample.comp", m_IBLBindingLayout, m_CubeDownsamplePipeline);

		// The procedural sky reads nothing: only its output and the sky parameters.
		nvrhi::BindingLayoutDesc proceduralLayoutDesc;
		proceduralLayoutDesc.visibility = nvrhi::ShaderType::Compute;
		proceduralLayoutDesc.bindings = {
			nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::ProceduralSkyParameters))
		};
		m_ProceduralSkyBindingLayout = Renderer::GetPipelines().GetBindingLayout(proceduralLayoutDesc);
		AddComputePipeline(pipelines, "IBL/ProceduralSky.comp", m_ProceduralSkyBindingLayout, m_ProceduralSkyPipeline);
		AddComputePipeline(pipelines, "IBL/Irradiance.comp", m_IBLBindingLayout, m_IrradiancePipeline);
		AddComputePipeline(pipelines, "IBL/Prefilter.comp", m_IBLBindingLayout, m_PrefilterPipeline);
		AddComputePipeline(pipelines, "IBL/BRDFLut.comp", m_IBLBindingLayout, m_BRDFLutPipeline);
	}

	void SceneRenderer::FillIBLResources()
	{
		// The environment BRDF depends on nothing but the shading model: compute it once.
		nvrhi::TextureDesc lutDesc;
		lutDesc.width = c_BRDFLutSize;
		lutDesc.height = c_BRDFLutSize;
		lutDesc.format = nvrhi::Format::RG16_FLOAT;
		lutDesc.isUAV = true;
		lutDesc.debugName = m_Specification.DebugName + ".BRDFLut";
		lutDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		lutDesc.keepInitialState = true;
		m_BRDFLut = m_Device->createTexture(lutDesc);
		ST_CORE_VERIFY(m_BRDFLut, "SceneRenderer: failed to create the BRDF lookup table");

		m_CommandList->open();
		// No probe in the list until a frame has some.
		const RenderData::ReflectionProbeBuffer noProbes = {};
		m_CommandList->writeBuffer(m_ReflectionProbeBuffer, &noProbes, sizeof(noProbes));
		DispatchIBL(m_CommandList, m_BRDFLutPipeline, Renderer::GetWhiteTexture(), nvrhi::AllSubresources, nvrhi::TextureDimension::Texture2D, m_BRDFLut, 0,
			nvrhi::TextureDimension::Texture2D, RenderData::IBLParameters { c_BRDFLutSize, 0, 0.0f, c_BRDFLutSamples }, 1);
		m_CommandList->close();
		m_Device->executeCommandList(m_CommandList);
		m_BRDFLutPipeline = nullptr;
	}

	void SceneRenderer::DispatchIBL(nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline, nvrhi::ITexture* source,
		const nvrhi::TextureSubresourceSet& sourceSubresources, nvrhi::TextureDimension sourceDimension, nvrhi::ITexture* output, uint32_t outputMip,
		nvrhi::TextureDimension outputDimension, const RenderData::IBLParameters& parameters, uint32_t layers, uint32_t outputFirstLayer)
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings = {
			nvrhi::BindingSetItem::Texture_SRV(0, source, nvrhi::Format::UNKNOWN, sourceSubresources, sourceDimension),
			nvrhi::BindingSetItem::Sampler(0, sourceDimension == nvrhi::TextureDimension::Texture2D ? m_EquirectSampler.Get() : m_LinearClampSampler.Get()),
			nvrhi::BindingSetItem::Texture_UAV(0, output, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(outputMip, 1, outputFirstLayer, layers), outputDimension),
			nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::IBLParameters))
		};
		nvrhi::BindingSetHandle bindingSet = m_Device->createBindingSet(setDesc, m_IBLBindingLayout);
		ST_CORE_VERIFY(bindingSet, "SceneRenderer: failed to create an image-based lighting binding set");

		nvrhi::ComputeState state;
		state.pipeline = pipeline;
		state.bindings = { bindingSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch(DispatchGroups(parameters.OutputSize), DispatchGroups(parameters.OutputSize), layers);
	}

	nvrhi::TextureHandle SceneRenderer::CreateEnvironmentTexture(nvrhi::ICommandList* commandList, uint32_t size, uint32_t mips, const char* name)
	{
		nvrhi::TextureDesc desc;
		desc.width = size;
		desc.height = size;
		desc.arraySize = 6;
		desc.mipLevels = mips;
		desc.dimension = nvrhi::TextureDimension::TextureCube;
		desc.format = c_EnvironmentFormat;
		desc.isUAV = true;
		desc.debugName = m_Specification.DebugName + "." + name;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		nvrhi::TextureHandle texture = m_Device->createTexture(desc);
		ST_CORE_VERIFY(texture, "SceneRenderer: failed to create the {} cubemap", name);
		// The new texture leaves its undefined layout whole, before any level is written. Left to the passes, each level would
		// leave it in a barrier of its own that waits for nothing (there is nothing to wait for in a new texture), recorded
		// between the writes of the other levels; on the RTX 5090 (driver 617.42) such a barrier could land after levels
		// already written and lose them: the atmosphere's first environment kept a black prefiltered map (its levels 0 to 3)
		// whenever the long multiple-scattering pass ran before it in the frame, so mirrors and rough metals reflected
		// nothing until the sun moved.
		commandList->setTextureState(texture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
		return texture;
	}

	SceneRenderer::EnvironmentMaps SceneRenderer::CreateEnvironmentMaps(nvrhi::ICommandList* commandList)
	{
		EnvironmentMaps maps;
		maps.Cube = CreateEnvironmentTexture(commandList, c_EnvironmentCubeSize, MipCountFor(c_EnvironmentCubeSize), "EnvironmentCube");
		maps.Irradiance = CreateEnvironmentTexture(commandList, c_IrradianceSize, 1, "Irradiance");
		maps.PrefilteredSize = m_Specification.Quality.EnvironmentResolution;
		maps.Prefiltered = CreateEnvironmentTexture(commandList, maps.PrefilteredSize, c_PrefilteredMipCount, "Prefiltered");
		commandList->commitBarriers();
		return maps;
	}

	void SceneRenderer::ReplacePrefilteredMap(nvrhi::ICommandList* commandList, EnvironmentMaps& maps, std::vector<nvrhi::ResourceHandle>& released)
	{
		if (maps.Prefiltered)
			released.emplace_back(maps.Prefiltered.Get());
		maps.PrefilteredSize = m_Specification.Quality.EnvironmentResolution;
		maps.Prefiltered = CreateEnvironmentTexture(commandList, maps.PrefilteredSize, c_PrefilteredMipCount, "Prefiltered");
		commandList->commitBarriers();
	}

	void SceneRenderer::ResizePrefilteredMap(nvrhi::ICommandList* commandList)
	{
		ST_PROFILE_FUNCTION();
		ST_CORE_ASSERT(m_Environment && !m_Environment->Atmosphere, "SceneRenderer: only a map's or a procedural sky's environment is resized in place");
		// The maps are copied: an environment map's are shared with renderers of the old size, which keep theirs (the radiance
		// cube and the irradiance are shared with them, read only).
		EnvironmentMaps maps = *m_Environment;
		std::vector<nvrhi::ResourceHandle> released;
		ReplacePrefilteredMap(commandList, maps, released);
		commandList->beginMarker("EnvironmentResolution");
		for (uint32_t mip = 0; mip < c_PrefilteredMipCount; mip++)
			FilterEnvironmentStep(commandList, maps, c_EnvironmentFilterSteps - c_PrefilteredMipCount + mip);
		commandList->endMarker();
		m_Environment = CreateRef<const EnvironmentMaps>(std::move(maps));
		if (m_Environment->Source)
			ShareEnvironment(m_Environment);
		Renderer::ReleaseDeferred(std::move(released));
		m_Stats.EnvironmentUpdates++;
	}

	void SceneRenderer::ProcessEnvironment(nvrhi::ICommandList* commandList, const Ref<Texture>& source)
	{
		ST_PROFILE_FUNCTION();
		EnvironmentMaps maps = CreateEnvironmentMaps(commandList);
		maps.Source = source;

		commandList->beginMarker("Environment");
		const uint32_t sourceWidth = source->GetWidth();
		DispatchIBL(commandList, m_EquirectToCubePipeline, source->GetGPUTexture(), nvrhi::AllSubresources, nvrhi::TextureDimension::Texture2D, maps.Cube, 0,
			nvrhi::TextureDimension::Texture2DArray, RenderData::IBLParameters { c_EnvironmentCubeSize, sourceWidth, 0.0f, 1 }, 6);
		FilterEnvironment(commandList, maps);
		commandList->endMarker();
		// Every path of a frame that recorded this executes its command list, and other renderers record (and execute) theirs
		// later on the same queue: a renderer that takes the maps over samples them only after they were computed.
		m_Environment = CreateRef<const EnvironmentMaps>(std::move(maps));
		ShareEnvironment(m_Environment);
		m_Stats.EnvironmentUpdates++;
	}

	struct SceneRenderer::SharedEnvironments
	{
		std::mutex Mutex; // Renderers draw on the main thread; the lock keeps the registry safe for any other
		// The entries do not keep the maps: they live as long as a renderer lights with them. A live entry's maps hold their
		// source texture, so its address names nothing else meanwhile. Keyed by the texture and the prefiltered size: renderers of
		// different EnvironmentResolution compute their own.
		std::map<std::pair<const Texture*, uint32_t>, std::weak_ptr<const EnvironmentMaps>> Maps;
	};

	SceneRenderer::SharedEnvironments& SceneRenderer::GetSharedEnvironments()
	{
		static SharedEnvironments s_SharedEnvironments;
		return s_SharedEnvironments;
	}

	Ref<const SceneRenderer::EnvironmentMaps> SceneRenderer::FindSharedEnvironment(const Texture& source, uint32_t prefilteredSize)
	{
		SharedEnvironments& shared = GetSharedEnvironments();
		std::scoped_lock<std::mutex> lock(shared.Mutex);
		auto it = shared.Maps.find({ &source, prefilteredSize });
		if (it == shared.Maps.end())
			return nullptr;
		Ref<const EnvironmentMaps> maps = it->second.lock();
		if (!maps || maps->Source.get() != &source)
		{
			shared.Maps.erase(it); // No renderer lights with it any more
			return nullptr;
		}
		return maps;
	}

	void SceneRenderer::ShareEnvironment(const Ref<const EnvironmentMaps>& environment)
	{
		ST_CORE_ASSERT(environment && environment->Source && !environment->Procedural, "SceneRenderer: only the maps of environment map textures are shared");
		SharedEnvironments& shared = GetSharedEnvironments();
		std::scoped_lock<std::mutex> lock(shared.Mutex);
		// Entries of maps no renderer holds any more go first, so the registry holds as many entries as maps in use.
		std::erase_if(shared.Maps, [](const auto& entry) { return entry.second.expired(); });
		shared.Maps[{ environment->Source.get(), environment->PrefilteredSize }] = environment;
	}

	void SceneRenderer::GenerateProceduralSky(nvrhi::ICommandList* commandList, const RenderData::ProceduralSkyParameters& parameters)
	{
		ST_PROFILE_FUNCTION();
		// The textures of the current procedural sky are rewritten in place: commands that still read them were recorded
		// earlier on the same queue, and the state tracking orders the writes after them. They are this renderer's own
		// (only maps computed from environment map textures are shared).
		EnvironmentMaps maps = m_Environment && m_Environment->Procedural ? *m_Environment : CreateEnvironmentMaps(commandList);
		maps.Source = nullptr;
		maps.Procedural = parameters;
		// A new EnvironmentResolution at the same time: only the prefiltered cube depends on it.
		std::vector<nvrhi::ResourceHandle> released;
		if (maps.PrefilteredSize != m_Specification.Quality.EnvironmentResolution)
			ReplacePrefilteredMap(commandList, maps, released);
		Renderer::ReleaseDeferred(std::move(released));

		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings = {
			nvrhi::BindingSetItem::Texture_UAV(0, maps.Cube, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(0, 1, 0, 6), nvrhi::TextureDimension::Texture2DArray),
			nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::ProceduralSkyParameters))
		};
		nvrhi::BindingSetHandle bindingSet = m_Device->createBindingSet(setDesc, m_ProceduralSkyBindingLayout);
		ST_CORE_VERIFY(bindingSet, "SceneRenderer: failed to create the procedural sky binding set");

		commandList->beginMarker("ProceduralSky");
		nvrhi::ComputeState state;
		state.pipeline = m_ProceduralSkyPipeline;
		state.bindings = { bindingSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch(DispatchGroups(parameters.Size.x), DispatchGroups(parameters.Size.x), 6);
		FilterEnvironment(commandList, maps);
		commandList->endMarker();
		m_Environment = CreateRef<const EnvironmentMaps>(std::move(maps));
		m_Stats.EnvironmentUpdates++;
	}

	void SceneRenderer::FilterEnvironment(nvrhi::ICommandList* commandList, const EnvironmentMaps& maps)
	{
		for (uint32_t step = 0; step < c_EnvironmentFilterSteps; step++)
			FilterEnvironmentStep(commandList, maps, step);
	}

	void SceneRenderer::FilterEnvironmentStep(nvrhi::ICommandList* commandList, const EnvironmentMaps& maps, uint32_t step)
	{
		const uint32_t cubeMips = MipCountFor(c_EnvironmentCubeSize);
		if (step == 0)
		{
			for (uint32_t mip = 1; mip < cubeMips; mip++)
			{
				const uint32_t size = std::max(1u, c_EnvironmentCubeSize >> mip);
				DispatchIBL(commandList, m_CubeDownsamplePipeline, maps.Cube, nvrhi::TextureSubresourceSet(mip - 1, 1, 0, 6), nvrhi::TextureDimension::Texture2DArray,
					maps.Cube, mip, nvrhi::TextureDimension::Texture2DArray, RenderData::IBLParameters { size, size * 2, 0.0f, 1 }, 6);
			}
			return;
		}

		const nvrhi::TextureSubresourceSet wholeCube(0, cubeMips, 0, 6);
		if (step == 1)
		{
			DispatchIBL(commandList, m_IrradiancePipeline, maps.Cube, wholeCube, nvrhi::TextureDimension::TextureCube, maps.Irradiance, 0,
				nvrhi::TextureDimension::Texture2DArray, RenderData::IBLParameters { c_IrradianceSize, c_EnvironmentCubeSize, 0.0f, c_IrradianceSamples }, 6);
			return;
		}
		const uint32_t mip = step - 2;
		ST_CORE_ASSERT(mip < c_PrefilteredMipCount, "Environment filter step {} out of range", step);
		const uint32_t size = std::max(1u, maps.PrefilteredSize >> mip);
		const float roughness = static_cast<float>(mip) / static_cast<float>(c_PrefilteredMipCount - 1);
		const uint32_t samples = RendererQuality::GetPrefilterSamples(maps.PrefilteredSize, mip);
		DispatchIBL(commandList, m_PrefilterPipeline, maps.Cube, wholeCube, nvrhi::TextureDimension::TextureCube, maps.Prefiltered, mip,
			nvrhi::TextureDimension::Texture2DArray, RenderData::IBLParameters { size, c_EnvironmentCubeSize, roughness, samples }, 6);
	}

	RenderData::ProceduralSkyParameters SceneRenderer::GetProceduralSkyParameters(const SkyLightComponent& sky, const RenderData::FrameConstants& frame) const
	{
		RenderData::ProceduralSkyParameters parameters = {};
		parameters.ZenithColor = SanitizeRadiance(sky.ZenithColor);
		parameters.HorizonColor = SanitizeRadiance(sky.HorizonColor);
		parameters.GroundColor = SanitizeRadiance(sky.GroundColor);
		// The sun sits where the scene's light comes from (CollectLights ran before), tinted like it.
		const bool hasSun = frame.DirectionalLightDirection.w > 0.0f;
		const glm::vec3 sunDirection = hasSun ? -glm::vec3(frame.DirectionalLightDirection) : GetDefaultSunDirection();
		const glm::vec3 sunColor = hasSun ? m_SunColor : glm::vec3(1.0f);
		const float sunSize = std::isfinite(sky.SunSize) ? std::clamp(sky.SunSize, 0.0f, 180.0f) : 0.0f;
		const float sunIntensity = std::isfinite(sky.SunIntensity) ? std::max(sky.SunIntensity, 0.0f) : 0.0f;
		parameters.SunDirection = glm::vec4(sunDirection, glm::radians(sunSize) * 0.5f);
		parameters.SunRadiance = SanitizeRadiance(IsFinite(sunColor) ? glm::max(sunColor, glm::vec3(0.0f)) * sunIntensity : glm::vec3(0.0f));
		parameters.Size = glm::uvec4(c_EnvironmentCubeSize, 0, 0, 0);
		return parameters;
	}

	bool SceneRenderer::UpdateEnvironment(Scene& scene, bool preview, RenderData::FrameConstants& frame, nvrhi::ICommandList* commandList)
	{
		frame.EnvironmentParams = glm::vec4(0.0f);
		frame.SkyParams = glm::vec4(0.0f);
		frame.SunDiskDirection = glm::vec4(0.0f);
		frame.SunDiskColor = glm::vec4(0.0f);
		m_SkyHorizon.reset();
		m_AtmosphereFrame = false;
		m_AerialScale = 0.0f;

		const SkyLightComponent* skyLight = nullptr;
		for (auto [entity, sky, world] : scene.GetRegistry().view<SkyLightComponent, WorldTransformComponent>().each())
		{
			if (world.ActiveInHierarchy)
			{
				skyLight = &sky;
				break;
			}
		}
		// The preview sky of an unlit scene in an editor view: the default procedural sky.
		SkyLightComponent previewSky;
		if (!skyLight && preview)
		{
			previewSky.Source = SkyLightSource::Procedural;
			skyLight = &previewSky;
		}
		const bool procedural = skyLight && skyLight->Source == SkyLightSource::Procedural;
		const bool atmosphere = skyLight && skyLight->Source == SkyLightSource::Atmosphere;
		// The atmosphere's tables and its second set of maps exist only while the sky is the atmosphere.
		if (!atmosphere)
			m_Atmosphere.reset();
		if (!skyLight || (!procedural && !atmosphere && !skyLight->EnvironmentMap.IsValid()))
		{
			m_Environment = nullptr; // Release the maps of a removed environment
			m_EnvironmentHold = nullptr;
			return true;
		}

		float rotation = 0.0f; // The procedural sky and the atmosphere are computed in world space: their sun follows the light
		float intensity = std::max(skyLight->Intensity, 0.0f);
		if (atmosphere)
		{
			m_EnvironmentHold = nullptr;
			if (!UpdateAtmosphere(*skyLight, frame, commandList))
			{
				m_Environment = nullptr;
				m_Atmosphere.reset();
				return false;
			}
			m_AtmosphereFrame = true;
			// Aerial perspective's distance scale (SetAerialPerspective decides the frame's with the camera): 0 when off,
			// non-finite values as 0, as SetHeightFog sanitizes its inputs.
			const float scale = skyLight->AerialPerspectiveScale;
			m_AerialScale = skyLight->AerialPerspective && std::isfinite(scale) ? std::clamp(scale, 0.0f, SkyLightComponent::c_MaxAerialPerspectiveScale) : 0.0f;
			// The tables and the environment hold the sky per lux of sun, scaled for storage (Atmosphere::c_StorageScale): times the
			// light's illuminance above the atmosphere, over the scale.
			intensity *= m_AtmosphereSunIlluminance / Atmosphere::c_StorageScale;
		}
		else if (procedural)
		{
			m_EnvironmentHold = nullptr;
			const RenderData::ProceduralSkyParameters parameters = GetProceduralSkyParameters(*skyLight, frame);
			// A mirrored view takes the sky the view it belongs to computed.
			if (!BorrowEnvironment(false))
			{
				if (!m_Environment || !m_Environment->Procedural || *m_Environment->Procedural != parameters)
					GenerateProceduralSky(commandList, parameters);
				else if (m_Environment->PrefilteredSize != m_Specification.Quality.EnvironmentResolution)
					ResizePrefilteredMap(commandList);
			}
		}
		else
		{
			Ref<Texture> texture = m_Assets.Resolve<Texture>(skyLight->EnvironmentMap, AssetPriority::High);
			if (!texture || !texture->GetGPUTexture())
			{
				// Constant ambient until the environment arrives (counted as pending by the resolve cache); the map is raised
				// whole as soon as it is loaded.
				HoldEnvironmentMap(skyLight->EnvironmentMap);
				return true;
			}
			// The environment is computed from the whole map: this renderer holds it whole in its streamer until then. Once
			// computed, the cube is all renderers sample, so nothing asks for the map's levels any more and they drop to its
			// tail; a renderer that starts lighting with the map afterwards takes over the environment another one computed.
			const uint32_t prefilteredSize = m_Specification.Quality.EnvironmentResolution;
			if (m_Environment && texture == m_Environment->Source && m_Environment->PrefilteredSize != prefilteredSize)
			{
				// A new EnvironmentResolution: the maps of a renderer of that size, or the current ones with their prefiltered cube
				// filtered again at it from their radiance cube. Never computed again from the map, whose levels dropped to its
				// tail: the scene would lose its sky and image light until they streamed back in.
				if (Ref<const EnvironmentMaps> shared = FindSharedEnvironment(*texture, prefilteredSize))
					m_Environment = std::move(shared);
				else
					ResizePrefilteredMap(commandList);
			}
			else if (!m_Environment || texture != m_Environment->Source)
			{
				if (Ref<const EnvironmentMaps> shared = FindSharedEnvironment(*texture, prefilteredSize))
				{
					m_Environment = std::move(shared);
				}
				else if (texture->GetResidentLevel() > 0)
				{
					HoldEnvironmentMap(skyLight->EnvironmentMap);
					m_Assets.CountPending(skyLight->EnvironmentMap);
					return true;
				}
				else
				{
					ProcessEnvironment(commandList, texture);
				}
			}
			m_EnvironmentHold = nullptr;
			rotation = glm::radians(skyLight->Rotation);
		}

		frame.EnvironmentParams = glm::vec4(std::isfinite(intensity) ? intensity : 0.0f, rotation, static_cast<float>(c_PrefilteredMipCount - 1), 1.0f);
		if (procedural)
			m_SkyHorizon = glm::vec3(SanitizeRadiance(skyLight->HorizonColor * frame.EnvironmentParams.x));
		const float backgroundMips = static_cast<float>(MipCountFor(c_EnvironmentCubeSize) - 1);
		// The atmosphere's background is drawn from its sky-view table, sharp.
		const float blur = atmosphere ? 0.0f : std::clamp(skyLight->BackgroundBlur, 0.0f, 1.0f);
		frame.SkyParams = glm::vec4(blur * backgroundMips, skyLight->ShowBackground ? 1.0f : 0.0f, 0.0f, 0.0f);
		m_Stats.EnvironmentLighting = true;
		return true;
	}

	void SceneRenderer::HoldEnvironmentMap(AssetHandle map)
	{
		// A need reported only in the frames this renderer draws would not do: one that draws now and then (the capture
		// renderer of a headless editor, whose viewport panel never draws) would find the map at its tail every time, its
		// levels raised for its frame and dropped again before its next. The hold lasts until the environment is computed.
		const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
		TextureStreamer* streamer = manager ? TextureStreamer::Find(*manager) : nullptr;
		if (!streamer)
		{
			m_EnvironmentHold = nullptr;
			return;
		}
		if (!m_EnvironmentHold || m_EnvironmentHold->Texture != map)
			m_EnvironmentHold = CreateRef<TextureHold>(TextureHold { map });
		// Again in every frame it waits: a hold placed in another manager's streamer (a project opened since) lapsed with it.
		streamer->Hold(m_EnvironmentHold);
	}

	bool SceneRenderer::CreateSceneBindingSets()
	{
		nvrhi::ITexture* blackCube = Renderer::GetBlackCubeTexture();
		nvrhi::ITexture* environmentCube = GetEnvironmentCube();
		const bool hasEnvironment = environmentCube != nullptr;
		const std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures> shadowMaps = GetBoundShadowMaps();
		const std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures> noShadowMaps = { m_DummyShadowMap.Get(), m_DummyShadowMap.Get() };
		nvrhi::ITexture* shadowRanges = m_ShadowRanges ? m_ShadowRanges.Get() : m_DummyShadowRanges.Get();
		nvrhi::ITexture* localShadowAtlas = m_LocalShadowAtlas ? m_LocalShadowAtlas.Get() : m_DummyLocalShadowAtlas.Get();
		nvrhi::ITexture* localShadowRanges = m_LocalShadowRanges ? m_LocalShadowRanges.Get() : m_DummyLocalShadowRanges.Get();
		nvrhi::ITexture* areaShadowMasks = m_AreaShadowMaskArray ? m_AreaShadowMaskArray.Get() : m_DummyAreaShadowMasks.Get();
		nvrhi::ITexture* localShadowBackAtlas = m_LocalShadowBackAtlas ? m_LocalShadowBackAtlas.Get() : m_DummyLocalShadowAtlas.Get();
		nvrhi::IBuffer* previousInstances = GetBoundPreviousInstances();
		nvrhi::IBuffer* previousPalette = GetBoundPreviousPalette();
		nvrhi::ITexture* skyView = GetBoundSkyView();
		nvrhi::ITexture* aerialVolume = GetBoundAerialVolume();
		nvrhi::ITexture* probeArray = GetBoundReflectionProbes();
		nvrhi::ITexture* probeIrradiance = GetBoundReflectionProbeIrradiance();
		nvrhi::ITexture* roomLight = GetBoundRoomLight();
		nvrhi::ITexture* screenReflections = GetBoundScreenReflections();
		nvrhi::ITexture* sceneColor = GetBoundSceneColor();
		const std::array<nvrhi::ITexture*, 12> giTextures = GetBoundGITextures();

		// The shadow pass reads the same resources except for its own draw list (and never the shadow maps it draws into, nor the
		// decals' cluster lists: binding those would make the shadow draws wait for the lists' build, which may run beside them).
		nvrhi::ITexture* screenShadows = GetBoundScreenShadows();
		auto create = [&](nvrhi::IBuffer* drawList, const std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures>& boundShadowMaps,
			nvrhi::ITexture* boundRanges, nvrhi::ITexture* boundAtlas, nvrhi::ITexture* boundMask, nvrhi::ITexture* boundLocalRanges, nvrhi::ITexture* boundAreaMasks, nvrhi::ITexture* boundBackAtlas,
			nvrhi::IBuffer* decalClusters)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::ConstantBuffer(3, m_GIFieldConstantBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_SceneGPU->GetInstanceBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(14, drawList),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(15, m_SceneGPU->GetPaletteBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(16, Renderer::GetTextureTable().GetBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(17, m_CascadeBuffer),
				nvrhi::BindingSetItem::Texture_SRV(18, screenReflections),
				nvrhi::BindingSetItem::Texture_SRV(19, sceneColor),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(20, previousInstances),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(21, previousPalette),
				// Read only in frames that show planes, which is when SRV 18 changes too.
				nvrhi::BindingSetItem::StructuredBuffer_SRV(23, m_PlanarFrame ? m_PlanarSurfaceBuffer : m_LightBuffer),
				nvrhi::BindingSetItem::Texture_SRV(27, skyView),
				nvrhi::BindingSetItem::Texture_SRV(28, boundMask),
				nvrhi::BindingSetItem::Texture_SRV(29, aerialVolume, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(32, boundRanges),
				nvrhi::BindingSetItem::Texture_SRV(33, Renderer::GetBlueNoiseTexture()),
				nvrhi::BindingSetItem::Texture_SRV(35, giTextures[0], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(37, giTextures[1], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(38, giTextures[2], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(39, giTextures[3], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(40, giTextures[4], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(54, giTextures[5], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(55, giTextures[6], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(61, giTextures[7], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(62, giTextures[8], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(63, giTextures[9], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(64, giTextures[10], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(65, giTextures[11], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(56, Renderer::GetAreaLightTable(), nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
					nvrhi::TextureDimension::Texture2DArray),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(57, m_LightShapeBuffer),
				nvrhi::BindingSetItem::Texture_SRV(58, boundLocalRanges),
				nvrhi::BindingSetItem::Texture_SRV(59, boundAreaMasks, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture2DArray),
				nvrhi::BindingSetItem::Texture_SRV(60, boundBackAtlas),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(66, m_MaterialViewBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(67, m_DecalBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(68, decalClusters),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_SceneGPU->GetMaterialBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(2, m_LightBuffer),
				nvrhi::BindingSetItem::Texture_SRV(3, hasEnvironment ? m_Environment->Irradiance.Get() : blackCube),
				nvrhi::BindingSetItem::Texture_SRV(4, hasEnvironment ? m_Environment->Prefiltered.Get() : blackCube),
				nvrhi::BindingSetItem::Texture_SRV(5, m_BRDFLut),
				nvrhi::BindingSetItem::Texture_SRV(6, hasEnvironment ? environmentCube : blackCube),
				nvrhi::BindingSetItem::Texture_SRV(7, boundShadowMaps[0]),
				nvrhi::BindingSetItem::Texture_SRV(85, boundShadowMaps[1]),
				nvrhi::BindingSetItem::Texture_SRV(8, boundAtlas),
				nvrhi::BindingSetItem::Texture_SRV(9, probeArray, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::TextureCubeArray),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(10, m_ReflectionProbeBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(86, m_RoomBuffer),
				nvrhi::BindingSetItem::Texture_SRV(89, roomLight, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(53, probeIrradiance, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::TextureCubeArray),
				nvrhi::BindingSetItem::Texture_SRV(11, m_AOTexture),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(12, m_ClusterBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(13, m_LocalShadowBuffer),
				nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
				nvrhi::BindingSetItem::Sampler(9, m_ShadowCompareSampler),
				nvrhi::BindingSetItem::Sampler(10, m_PointClampSampler)
			};
			for (uint32_t index = 0; index < RenderData::c_SamplerCount; index++)
				desc.bindings.push_back(nvrhi::BindingSetItem::Sampler(0, m_MaterialSamplers[index]).setArrayElement(index));
			return m_Device->createBindingSet(desc, m_SceneBindingLayout);
		};
		m_SceneBindingSet = create(m_DrawListBuffer, shadowMaps, shadowRanges, localShadowAtlas, screenShadows, localShadowRanges, areaShadowMasks, localShadowBackAtlas,
			m_DecalClusterBuffer);
		m_ShadowBindingSet = create(m_ShadowDrawListBuffer, noShadowMaps, m_DummyShadowRanges, m_DummyLocalShadowAtlas, Renderer::GetWhiteTexture(),
			m_DummyLocalShadowRanges, m_DummyAreaShadowMasks, m_DummyLocalShadowAtlas, m_ShadowDecalClusterBuffer);
		// The GPU-driven path's passes read the draw list its culling writes.
		const bool gpuSets = m_GPUDrawListBuffer != nullptr;
		m_GPUSceneBindingSet = gpuSets ? create(m_GPUDrawListBuffer, shadowMaps, shadowRanges, localShadowAtlas, screenShadows, localShadowRanges, areaShadowMasks,
			localShadowBackAtlas, m_DecalClusterBuffer)
			: nullptr;
		m_GPUShadowBindingSet = gpuSets ? create(m_GPUDrawListBuffer, noShadowMaps, m_DummyShadowRanges, m_DummyLocalShadowAtlas, Renderer::GetWhiteTexture(),
			m_DummyLocalShadowRanges, m_DummyAreaShadowMasks, m_DummyLocalShadowAtlas, m_ShadowDecalClusterBuffer) : nullptr;

		nvrhi::BindingSetDesc clusterSet;
		clusterSet.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(13, m_LightBoundsBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(21, m_LightCountBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_ClusterBuffer)
		};
		m_ClusterBindingSet = m_Device->createBindingSet(clusterSet, m_ClusterBindingLayout);
		nvrhi::BindingSetDesc decalClusterSet;
		decalClusterSet.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(13, m_DecalBoundsBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_DecalClusterBuffer)
		};
		m_DecalClusterBindingSet = m_Device->createBindingSet(decalClusterSet, m_DecalClusterBindingLayout);

		m_BoundEnvironmentCube = environmentCube;
		m_BoundIrradiance = GetIrradianceMap();
		m_BoundPrefiltered = GetPrefilteredMap();
		m_BoundShadowMaps = shadowMaps;
		m_BoundShadowRanges = shadowRanges;
		m_BoundScreenShadows = screenShadows;
		m_BoundLocalShadowAtlas = localShadowAtlas;
		m_BoundLocalShadowRanges = localShadowRanges;
		m_BoundAreaShadowMasks = areaShadowMasks;
		m_BoundLocalShadowBackAtlas = localShadowBackAtlas;
		m_BoundSceneGPUVersion = m_SceneGPU->GetBufferVersion();
		m_BoundTextureTableVersion = Renderer::GetTextureTable().GetBufferVersion();
		m_BoundPreviousInstances = previousInstances;
		m_BoundPreviousPalette = previousPalette;
		m_BoundSkyView = skyView;
		m_BoundAerialVolume = aerialVolume;
		m_BoundReflectionProbes = probeArray;
		m_BoundScreenReflections = screenReflections;
		m_BoundSceneColor = sceneColor;
		m_BoundGITextures = giTextures;
		if (!m_SceneBindingSet || !m_ShadowBindingSet || !m_ClusterBindingSet || !m_DecalClusterBindingSet || (gpuSets && (!m_GPUSceneBindingSet || !m_GPUShadowBindingSet)))
		{
			m_SceneBindingSet = nullptr; // Recreated next frame
			return false;
		}
		return true;
	}

	nvrhi::IBuffer* SceneRenderer::GetBoundPreviousInstances() const
	{
		if (m_Lent.PreviousInstances)
			return m_Lent.PreviousInstances;
		// Without a motion history the scene's own buffers stand in (nothing reads them then).
		return m_PreviousInstances ? m_PreviousInstances.Get() : m_SceneGPU->GetInstanceBuffer();
	}

	nvrhi::IBuffer* SceneRenderer::GetBoundPreviousPalette() const
	{
		if (m_Lent.PreviousPalette)
			return m_Lent.PreviousPalette;
		return m_PreviousPalette ? m_PreviousPalette.Get() : m_SceneGPU->GetPaletteBuffer();
	}

	void SceneRenderer::AddMotionPipelines(PipelineRequests& pipelines)
	{
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::MotionCopyParameters))
		};
		m_MotionCopyLayout = Renderer::GetPipelines().GetBindingLayout(layout);
		AddComputePipeline(pipelines, "Scene/MotionCopy.comp", m_MotionCopyLayout, m_MotionCopyPipeline);
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		m_MeshVelocityVertexShader = shaders.Get("Scene/MeshVelocity.vert");
		m_SkinnedMeshVelocityVertexShader = shaders.Get("Scene/MeshSkinnedVelocity.vert");
		m_PrepassVelocityPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/DepthPrepassVelocity.frag" : "Scene/DepthPrepassNoEntityIDsVelocity.frag");
		m_GlassVelocityPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassVelocity.frag" : "Scene/ForwardGlassNoEntityIDsVelocity.frag");
		m_GlassVelocityFieldPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassVelocityField.frag" : "Scene/ForwardGlassNoEntityIDsVelocityField.frag");
		m_GlassVelocityAreaPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassVelocityAreaLights.frag"
			: "Scene/ForwardGlassNoEntityIDsVelocityAreaLights.frag");
		m_GlassVelocityAreaFieldPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassVelocityAreaLightsField.frag"
			: "Scene/ForwardGlassNoEntityIDsVelocityAreaLightsField.frag");
		m_GlassVelocityFieldNearPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassVelocityFieldNear.frag"
			: "Scene/ForwardGlassNoEntityIDsVelocityFieldNear.frag");
		m_GlassVelocityAreaFieldNearPixelShader = shaders.Get(m_Specification.EntityIDs ? "Scene/ForwardGlassVelocityAreaLightsFieldNear.frag"
			: "Scene/ForwardGlassNoEntityIDsVelocityAreaLightsFieldNear.frag");
		ST_CORE_VERIFY(m_MeshVelocityVertexShader && m_SkinnedMeshVelocityVertexShader && m_PrepassVelocityPixelShader && m_GlassVelocityPixelShader
			&& m_GlassVelocityFieldPixelShader && m_GlassVelocityAreaPixelShader && m_GlassVelocityAreaFieldPixelShader
			&& m_GlassVelocityFieldNearPixelShader && m_GlassVelocityAreaFieldNearPixelShader,
			"SceneRenderer: the velocity shaders are missing");
	}

	bool SceneRenderer::EnsureMotionTargets()
	{
		if (!m_MotionCopyPipeline)
		{
			PipelineRequests pipelines;
			AddMotionPipelines(pipelines);
			const bool created = pipelines.Create(Renderer::GetPipelines());
			ST_CORE_VERIFY(created, "SceneRenderer: failed to create the motion copy pipeline");
		}
		if (!m_VelocityTexture)
		{
			m_VelocityTexture = CreateRenderTarget(m_Device, m_ViewportSize.x, m_ViewportSize.y, c_VelocityFormat, m_Specification.DebugName + ".Velocity", false);
			if (m_VelocityTexture)
			{
				nvrhi::FramebufferDesc desc;
				desc.addColorAttachment(m_NormalTexture);
				if (m_EntityIDTexture)
					desc.addColorAttachment(m_EntityIDTexture);
				desc.addColorAttachment(m_VelocityTexture);
				desc.setDepthAttachment(m_DepthTexture);
				m_MotionPrepassFramebuffer = m_Device->createFramebuffer(desc);
				// Glass writes its motion after its color and entity ids, as the prepass does after its normals.
				nvrhi::FramebufferDesc glassDesc;
				glassDesc.addColorAttachment(m_HDRTexture);
				if (m_EntityIDTexture)
					glassDesc.addColorAttachment(m_EntityIDTexture);
				glassDesc.addColorAttachment(m_VelocityTexture);
				glassDesc.setDepthAttachment(m_DepthTexture);
				m_GlassMotionFramebuffer = m_Device->createFramebuffer(glassDesc);
			}
			if (!m_VelocityTexture || !m_MotionPrepassFramebuffer || !m_GlassMotionFramebuffer)
			{
				m_VelocityTexture = nullptr;
				m_MotionPrepassFramebuffer = nullptr;
				m_GlassMotionFramebuffer = nullptr;
				m_Errors.Report(fmt::format("failed to create the velocity target for a {}x{} viewport; rendering without motion", m_ViewportSize.x, m_ViewportSize.y));
				return false;
			}
		}
		return true;
	}

	bool SceneRenderer::EnsureMotionResources(bool keepContents)
	{
		if (!EnsureMotionTargets())
			return false;
		if (m_Lent.Motion)
			return true; // The history is the view's
		if (!keepContents)
		{
			m_GrownPreviousInstances = nullptr;
			m_GrownPreviousPalette = nullptr;
		}
		const auto ensure = [&](nvrhi::BufferHandle& buffer, nvrhi::BufferHandle& grown, uint64_t capacity, uint32_t elementSize, const char* name)
		{
			const uint64_t bytes = std::max<uint64_t>(capacity, 1) * elementSize;
			if (buffer && buffer->getDesc().byteSize >= bytes)
				return true;
			nvrhi::BufferDesc desc;
			desc.byteSize = bytes;
			desc.structStride = elementSize;
			desc.canHaveUAVs = true;
			desc.debugName = m_Specification.DebugName + "." + name;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			nvrhi::BufferHandle created = m_Device->createBuffer(desc);
			if (!created)
			{
				m_Errors.Report(fmt::format("failed to allocate the motion history's {} buffer ({} bytes); rendering without motion", name, bytes));
				return false;
			}
			// A history the frame compares with moves over at its start (RecordMotionGrowth); frames in flight may read the old one.
			if (keepContents && buffer)
				grown = buffer;
			else if (buffer)
				Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(buffer.Get()) });
			buffer = std::move(created);
			return true;
		};
		return ensure(m_PreviousInstances, m_GrownPreviousInstances, m_SceneGPU->GetInstanceCapacity(), sizeof(RenderData::InstanceData), "PreviousInstances")
			&& ensure(m_PreviousPalette, m_GrownPreviousPalette, m_SceneGPU->GetPaletteCapacity(), sizeof(RenderData::AffineTransform), "PreviousPalette");
	}

	void SceneRenderer::RecordMotionGrowth(nvrhi::ICommandList* commandList)
	{
		const auto grow = [commandList](nvrhi::BufferHandle& grown, nvrhi::IBuffer* buffer)
		{
			if (!grown)
				return;
			// The new space holds zeros, no instance's entity (0 is none): what is drawn there first moves with the camera only.
			// NVRHI places no barrier between transfers into a buffer that stays a copy destination, so the clear and the copy
			// each end with a transition of their own (the frame's copy at its end may write the whole buffer again, with no pass
			// reading it in between when nothing is drawn).
			const auto barrier = [commandList, buffer]()
			{
				commandList->setBufferState(buffer, nvrhi::ResourceStates::ShaderResource);
				commandList->commitBarriers();
			};
			commandList->clearBufferUInt(buffer, 0);
			barrier();
			commandList->copyBuffer(buffer, 0, grown, 0, grown->getDesc().byteSize);
			barrier();
			Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(grown.Get()) });
			grown = nullptr;
		};
		grow(m_GrownPreviousInstances, m_PreviousInstances);
		grow(m_GrownPreviousPalette, m_PreviousPalette);
	}

	void SceneRenderer::RecordMotionCopy(nvrhi::ICommandList* commandList, const RenderScene& renderScene, bool full)
	{
		// Per buffer: copied whole, or the elements written since the history's version, listed (each once, in order).
		struct Part
		{
			nvrhi::IBuffer* Source = nullptr;
			nvrhi::IBuffer* Destination = nullptr;
			uint64_t Capacity = 0;
			uint32_t ElementSize = 0;
			bool Full = false;
			uint32_t ListOffset = 0;
			uint32_t Count = 0;
		};
		std::array<Part, 2> parts;
		parts[0] = Part { m_SceneGPU->GetInstanceBuffer(), m_PreviousInstances, m_SceneGPU->GetInstanceCapacity(), sizeof(RenderData::InstanceData) };
		parts[1] = Part { m_SceneGPU->GetPaletteBuffer(), m_PreviousPalette, m_SceneGPU->GetPaletteCapacity(), sizeof(RenderData::AffineTransform) };
		m_MotionCopyList.clear();
		for (size_t index = 0; index < parts.size(); index++)
		{
			Part& part = parts[index];
			m_MotionRanges.clear();
			const bool logged = !full
				&& (index == 0 ? m_SceneGPU->GetInstanceWrites(m_MotionSceneId, m_MotionWriteVersion, m_MotionRanges)
					: m_SceneGPU->GetPaletteWrites(m_MotionSceneId, m_MotionWriteVersion, m_MotionRanges));
			if (!logged)
			{
				part.Full = true;
				continue;
			}
			part.ListOffset = static_cast<uint32_t>(m_MotionCopyList.size());
			std::sort(m_MotionRanges.begin(), m_MotionRanges.end());
			uint64_t covered = 0; // Elements before it are listed
			for (const auto& [first, count] : m_MotionRanges)
			{
				const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(first) + count, part.Capacity);
				for (uint64_t element = std::max<uint64_t>(first, covered); element < end; element++)
					m_MotionCopyList.push_back(static_cast<uint32_t>(element));
				covered = std::max(covered, end);
			}
			part.Count = static_cast<uint32_t>(m_MotionCopyList.size() - part.ListOffset);
			// A list of half the buffer copies no faster than the whole buffer.
			if (static_cast<uint64_t>(part.Count) * 2 > part.Capacity)
			{
				m_MotionCopyList.resize(part.ListOffset);
				part.Count = 0;
				part.Full = true;
			}
		}

		bool listReady = m_MotionCopyList.empty();
		if (!listReady)
		{
			bool listRecreated = false;
			listReady = EnsureBufferCapacity(m_MotionCopyListBuffer, m_MotionCopyList.size(), sizeof(uint32_t), "MotionCopyList", listRecreated);
			if (listReady)
				commandList->writeBuffer(m_MotionCopyListBuffer, m_MotionCopyList.data(), m_MotionCopyList.size() * sizeof(uint32_t));
		}
		for (size_t index = 0; index < parts.size(); index++)
		{
			Part& part = parts[index];
			if (!part.Full && part.Count > 0)
			{
				const std::array<const nvrhi::IBuffer*, 3> bound = { part.Source, m_MotionCopyListBuffer.Get(), part.Destination };
				if (listReady && (!m_MotionCopySets[index] || m_MotionCopyBound[index] != bound))
				{
					nvrhi::BindingSetDesc desc;
					desc.bindings = {
						nvrhi::BindingSetItem::StructuredBuffer_SRV(0, part.Source),
						nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_MotionCopyListBuffer),
						nvrhi::BindingSetItem::StructuredBuffer_UAV(0, part.Destination),
						nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::MotionCopyParameters))
					};
					m_MotionCopySets[index] = m_Device->createBindingSet(desc, m_MotionCopyLayout);
					m_MotionCopyBound[index] = m_MotionCopySets[index] ? bound : std::array<const nvrhi::IBuffer*, 3> {};
				}
				// Without its list or binding set the buffer is copied whole.
				part.Full = !listReady || !m_MotionCopySets[index];
			}
			if (part.Full)
			{
				const uint64_t bytes = std::min(part.Source->getDesc().byteSize, part.Destination->getDesc().byteSize);
				commandList->copyBuffer(part.Destination, 0, part.Source, 0, bytes);
				part.Count = static_cast<uint32_t>(bytes / part.ElementSize);
				continue;
			}
			if (part.Count == 0)
				continue;
			// At most 65535 groups of 64 elements per dispatch.
			constexpr uint32_t c_GroupSize = 64;
			constexpr uint32_t c_MaxEntriesPerDispatch = 65535 * c_GroupSize;
			nvrhi::ComputeState state;
			state.pipeline = m_MotionCopyPipeline;
			state.bindings = { m_MotionCopySets[index] };
			commandList->setComputeState(state);
			for (uint32_t first = 0; first < part.Count; first += c_MaxEntriesPerDispatch)
			{
				const RenderData::MotionCopyParameters parameters = { first, part.Count, part.ElementSize / 4, part.ListOffset };
				commandList->setPushConstants(&parameters, sizeof(parameters));
				commandList->dispatch((std::min(part.Count - first, c_MaxEntriesPerDispatch) + c_GroupSize - 1) / c_GroupSize, 1, 1);
			}
		}
		m_Stats.MotionFullCopy = parts[0].Full || parts[1].Full;
		m_Stats.MotionCopiedInstances = parts[0].Count;
		m_Stats.MotionCopiedJoints = parts[1].Count;
		m_MotionSceneId = renderScene.GetId();
		m_MotionWriteVersion = m_SceneGPU->GetWriteVersion();
		m_MotionRender = m_RenderCount + 1;
	}

	const HeightFogComponent* SceneRenderer::FindHeightFog(Scene& scene)
	{
		for (auto [entity, fog, world] : scene.GetRegistry().view<HeightFogComponent, WorldTransformComponent>().each())
		{
			if (world.ActiveInHierarchy)
				return &fog;
		}
		return nullptr;
	}

	void SceneRenderer::SetHeightFog(Scene& scene, const SceneCamera& camera, RenderData::FrameConstants& frame)
	{
		frame.FogDensity = glm::vec4(0.0f);
		frame.FogColor = glm::vec4(0.0f);
		frame.FogLight = glm::vec4(0.0f);
		// FogParams.z and w are aerial perspective's (SetAerialPerspective, after this).
		frame.FogParams.x = 0.0f;
		frame.FogParams.y = 0.0f;
		const HeightFogComponent* fog = FindHeightFog(scene);
		if (!fog)
			return;

		// Values the shaders may use (files and commands keep them in their ranges; this keeps them finite whatever wrote them).
		const auto finiteOr = [](float value, float fallback) { return std::isfinite(value) ? value : fallback; };
		const float density = std::max(finiteOr(fog->Density, 0.0f), 0.0f);
		const float falloff = std::max(finiteOr(fog->HeightFalloff, HeightFogComponent::c_MinHeightFalloff), HeightFogComponent::c_MinHeightFalloff);
		const float startDistance = std::max(finiteOr(fog->StartDistance, 0.0f), 0.0f);
		// The camera's height above the base height, subtracted in double so a camera far from the base keeps its precision.
		constexpr double c_MaxHeight = 1.0e9;
		const double height = static_cast<double>(camera.Position.y) - static_cast<double>(finiteOr(fog->BaseHeight, 0.0f));
		frame.FogDensity = glm::vec4(density, falloff, static_cast<float>(std::isfinite(height) ? std::clamp(height, -c_MaxHeight, c_MaxHeight) : 0.0), startDistance);
		frame.FogColor = glm::vec4(glm::vec3(SanitizeRadiance(fog->Color)), std::clamp(finiteOr(fog->MaxOpacity, 1.0f), 0.0f, 1.0f));
		// The light it scatters besides the sun's. The procedural sky's horizon, the haze its gradient ends in: fog that hides
		// the distance then meets the sky at the horizon without a seam (the irradiance from above, mostly the zenith's color,
		// made a darker band there). An environment map's irradiance from above, read on the GPU. Without an environment, what
		// lights the scene's surfaces then (the ambient color). Without ColorFromSky, Color itself is the fog's radiance.
		if (!fog->ColorFromSky)
			frame.FogLight = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
		else if (m_AtmosphereFrame)
			frame.FogLight = glm::vec4(0.0f, 0.0f, 0.0f, 2.0f); // Its sky-view table at the horizon, read on the GPU
		else if (m_SkyHorizon)
			frame.FogLight = glm::vec4(*m_SkyHorizon, 0.0f);
		else if (frame.EnvironmentParams.w > 0.0f)
			frame.FogLight = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		else
			frame.FogLight = SanitizeRadiance(glm::vec3(frame.AmbientColor));
		const float sunScattering = std::clamp(finiteOr(fog->SunScattering, 0.0f), 0.0f, 1.0f);
		frame.FogParams.x = 1.0f;
		frame.FogParams.y = sunScattering * HeightFogComponent::c_MaxSunAsymmetry;
		m_Stats.HeightFog = true;
	}

	entt::entity SceneRenderer::FindPostProcess(Scene& scene)
	{
		for (auto [entity, postProcess, world] : scene.GetRegistry().view<PostProcessComponent, WorldTransformComponent>().each())
		{
			if (world.ActiveInHierarchy)
				return entity;
		}
		return entt::null;
	}

	PostProcessComponent SceneRenderer::GetPostProcessSettings(Scene& scene)
	{
		const entt::entity entity = FindPostProcess(scene);
		return entity == entt::null ? PostProcessComponent() : scene.GetRegistry().get<PostProcessComponent>(entity);
	}

	void SceneRenderer::ReserveFrameConstantVersions()
	{
		ST_PROFILE_FUNCTION();
		// Frames the GPU finished release their versions; while the frame could still need more than are free, the renderer
		// waits for its oldest frame (only callers that outrun the GPU by about 8 frames get there).
		while (!m_SubmittedFrameConstants.empty() && m_Device->pollEventQuery(m_SubmittedFrameConstants.front().Done))
			ReleaseOldestFrameConstants();
		while (!m_SubmittedFrameConstants.empty() && m_SubmittedFrameConstantWrites + c_MaxFrameConstantWrites > c_FrameConstantVersions)
		{
			// The poll after the wait matters: NVRHI's Vulkan wait leaves behind the queue's completion value that the buffer's
			// versions are checked against, and a poll brings it up to date.
			nvrhi::IEventQuery* oldest = m_SubmittedFrameConstants.front().Done;
			m_Device->waitEventQuery(oldest);
			m_Device->pollEventQuery(oldest);
			ReleaseOldestFrameConstants();
		}
		m_FrameConstantWrites = 0;
		m_TonemapConstantsWritten = false;
	}

	void SceneRenderer::WriteFrameConstants(nvrhi::ICommandList* commandList, const RenderData::FrameConstants& frame)
	{
		ST_CORE_ASSERT(m_FrameConstantWrites < c_MaxFrameConstantWrites, "SceneRenderer: a frame writes FrameConstants at most {} times", c_MaxFrameConstantWrites);
		commandList->writeBuffer(m_FrameConstantBuffer, &frame, sizeof(frame));
		m_FrameConstantWrites++;
	}

	size_t SceneRenderer::GetMaterialViewRows() const
	{
		return m_SceneGPU->GetBoxWorldSlots().size() + m_SceneGPU->GetRipples().size() * MaterialRipples::c_RowCount;
	}

	void SceneRenderer::UploadMaterialViews(nvrhi::ICommandList* commandList, const glm::vec3& cameraPosition, double time, double sincePrevious, bool bufferRecreated)
	{
		// The camera's place in each box-world material's tiles (MaterialGPU::GetBoxWorldOffset) and the rippling materials' waves
		// there at the scene's time, both worked out in double: written again only when a row changed (the camera moved, time went
		// on, a material changed) or the buffer is new.
		const std::span<const uint32_t> slots = m_SceneGPU->GetBoxWorldSlots();
		const std::span<const MaterialRipples::Settings> ripples = m_SceneGPU->GetRipples();
		m_MaterialViewBuild.resize(GetMaterialViewRows());
		for (size_t index = 0; index < slots.size(); index++)
		{
			const RenderData::MaterialData* data = slots[index] != RenderSceneGPU::c_NoBoxWorldSlot ? m_SceneGPU->GetMaterialData(slots[index]) : nullptr;
			m_MaterialViewBuild[index] = data ? MaterialGPU::GetBoxWorldOffset(cameraPosition, glm::vec2(data->UVTransform)) : RenderData::BoxWorldOffset(0.0f);
		}
		for (size_t index = 0; index < ripples.size(); index++)
		{
			RenderData::RippleWave* waves = m_MaterialViewBuild.data() + slots.size() + index * MaterialRipples::c_RowCount;
			MaterialRipples::Build(ripples[index], cameraPosition, time, std::span<RenderData::RippleWave, MaterialRipples::c_WaveCount>(waves, MaterialRipples::c_WaveCount));
			MaterialRipples::BuildTurns(ripples[index], sincePrevious, std::span<const RenderData::RippleWave, MaterialRipples::c_WaveCount>(waves, MaterialRipples::c_WaveCount),
				std::span<glm::vec4, MaterialRipples::c_WaveCount / 2>(waves + MaterialRipples::c_WaveCount, MaterialRipples::c_WaveCount / 2));
			MaterialRipples::BuildGusts(ripples[index], cameraPosition, time,
				std::span<glm::vec4, MaterialRipples::c_GustCount>(waves + MaterialRipples::c_WaveCount + MaterialRipples::c_WaveCount / 2, MaterialRipples::c_GustCount));
		}
		if (m_MaterialViewBuild.empty() || (!bufferRecreated && m_MaterialViewBuild == m_MaterialViewUploaded))
			return;
		commandList->writeBuffer(m_MaterialViewBuffer, m_MaterialViewBuild.data(), m_MaterialViewBuild.size() * sizeof(glm::vec4));
		m_MaterialViewUploaded = m_MaterialViewBuild;
	}

	void SceneRenderer::ExecuteFrame(nvrhi::ICommandList* commandList)
	{
		m_Device->executeCommandList(commandList);
		if (m_FrameConstantWrites == 0)
			return;
		nvrhi::EventQueryHandle done;
		if (!m_FreeFrameConstantQueries.empty())
		{
			done = std::move(m_FreeFrameConstantQueries.back());
			m_FreeFrameConstantQueries.pop_back();
			m_Device->resetEventQuery(done);
		}
		else
		{
			done = m_Device->createEventQuery();
		}
		m_Device->setEventQuery(done, nvrhi::CommandQueue::Graphics);
		m_SubmittedFrameConstants.push_back({ std::move(done), m_FrameConstantWrites });
		m_SubmittedFrameConstantWrites += m_FrameConstantWrites;
		m_FrameConstantWrites = 0;
	}

	void SceneRenderer::ReleaseOldestFrameConstants()
	{
		SubmittedFrameConstants& oldest = m_SubmittedFrameConstants.front();
		m_SubmittedFrameConstantWrites -= oldest.Writes;
		m_FreeFrameConstantQueries.push_back(std::move(oldest.Done));
		m_SubmittedFrameConstants.pop_front();
	}

	float SceneRenderer::GetPreExposureFor(float stops)
	{
		if (!std::isfinite(stops))
			return 1.0f;
		const float rounded = std::round(std::clamp(stops, static_cast<float>(-c_MaxPreExposureStops), static_cast<float>(c_MaxPreExposureStops)));
		return std::ldexp(1.0f, static_cast<int>(rounded));
	}

	void SceneRenderer::StartPreExposureEpoch()
	{
		m_PreExposureEpoch++;
		// The stats report what this stretch metered: nothing until its first readback arrives, not the previous stretch's (a
		// scene metered before a reset or a stretch of manual exposure).
		m_MeteredLog2Luminance.reset();
		m_MeteredKeyStops = 0.0f;
	}

	void SceneRenderer::ChoosePreExposure(const PostProcessComponent& settings, const SceneRenderOptions& options, bool hold)
	{
		if (m_ResetPreExposure)
		{
			m_ResetPreExposure = false;
			m_PreExposure = 1.0f;
			m_PreExposureSettled = false;
			StartPreExposureEpoch();
		}
		const bool automatic = !options.PreExposure && settings.AutoExposure;
		if (!automatic)
		{
			// Readbacks of the automatic exposure before this stretch say nothing about the frames after it.
			if (m_PreExposureAutomatic)
				StartPreExposureEpoch();
			m_PreExposureAutomatic = false;
			if (options.PreExposure)
				m_PreExposure = *options.PreExposure > 0.0f ? GetPreExposureFor(std::log2(*options.PreExposure)) : 1.0f;
			else
				m_PreExposure = GetPreExposureFor(std::clamp(settings.Exposure, -20.0f, 20.0f)); // The power of two nearest 2^Exposure
			m_PreExposureSettled = true;
			return;
		}
		// A lighting view of values (not light) meters nothing worth following: the pre-exposure keeps its value until the view
		// ends (BeginLightingViewFrame starts a new epoch then), settled, since the values it writes are unexposed.
		if (hold)
		{
			m_PreExposureSettled = true;
			return;
		}
		if (!m_PreExposureAutomatic)
		{
			m_PreExposureAutomatic = true;
			m_PreExposureSettled = false; // Until a readback of this stretch arrives
		}

		// The newest readback of this epoch that completed and was not read yet.
		ExposureReadback* newest = nullptr;
		for (ExposureReadback& entry : m_ExposureReadbacks)
		{
			if (entry.Readback->IsPending() && entry.Epoch == m_PreExposureEpoch && entry.Render > m_ExposureReadbackSeen && entry.Readback->IsReady()
				&& (!newest || entry.Render > newest->Render))
				newest = &entry;
		}
		if (!newest)
			return;
		m_ExposureReadbackSeen = newest->Render;
		float values[3] = {};
		if (!newest->Readback->Read(values, sizeof(values)))
			return;
		m_MeteredLog2Luminance = values[RenderData::c_ExposureLogLuminance];
		m_MeteredKeyStops = values[RenderData::c_ExposureKeyStops];
		const float multiplier = values[RenderData::c_ExposureMultiplier];
		if (!(multiplier > 0.0f) || !std::isfinite(multiplier))
			return; // Nothing to follow (an image that metered nothing keeps its exposure)
		// A target beyond the pre-exposure's range keeps the limit it reached.
		const float target = std::log2(multiplier) - static_cast<float>(c_PreExposureHeadroomStops);
		const float candidate = GetPreExposureFor(target);
		if (std::abs(std::log2(m_PreExposure) - target) > 1.0f && candidate != m_PreExposure)
		{
			m_PreExposure = candidate;
			m_PreExposureSettled = false;
		}
		else if (newest->PreExposure == m_PreExposure)
		{
			m_PreExposureSettled = true;
		}
	}

	bool SceneRenderer::EnsureTemporalResources()
	{
		if (m_HistoryTextures[0])
			return true;

		const uint32_t width = m_ViewportSize.x;
		const uint32_t height = m_ViewportSize.y;
		std::array<nvrhi::TextureHandle, 2> textures;
		for (uint32_t index = 0; index < 2; index++)
		{
			nvrhi::TextureDesc desc;
			desc.width = width;
			desc.height = height;
			desc.format = c_HDRFormat;
			desc.isUAV = true;
			desc.debugName = fmt::format("{}.History{}", m_Specification.DebugName, index);
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			textures[index] = m_Device->createTexture(desc);
		}
		bool created = textures[0] && textures[1];
		std::array<nvrhi::BindingSetHandle, 2> resolveSets;
		std::array<nvrhi::BindingSetHandle, 2> exposureSets;
		std::array<nvrhi::BindingSetHandle, 2> bloomSets;
		std::array<nvrhi::BindingSetHandle, 2> tonemapSets;
		for (uint32_t index = 0; created && index < 2; index++)
		{
			nvrhi::BindingSetDesc resolve;
			resolve.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, m_HDRTexture),
				nvrhi::BindingSetItem::Texture_SRV(23, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(24, m_VelocityTexture),
				nvrhi::BindingSetItem::Texture_SRV(25, textures[index]),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(26, m_ExposureBuffer),
				// Renderers without effect passes read none (ReactiveMask 0).
				nvrhi::BindingSetItem::Texture_SRV(30, m_ReactiveTexture ? m_ReactiveTexture.Get() : Renderer::GetBlackTexture()),
				nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
				nvrhi::BindingSetItem::Texture_UAV(0, textures[1 - index]),
				nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::TemporalParameters))
			};
			resolveSets[index] = m_Device->createBindingSet(resolve, m_TemporalBindingLayout);
			// The post-processing of the image a texture holds, as of the HDR target's (CreateRenderTargets).
			nvrhi::BindingSetDesc exposure;
			exposure.bindings = {
				nvrhi::BindingSetItem::Texture_SRV(0, textures[index]),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_HistogramBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_ExposureBuffer),
				nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::ExposureParameters))
			};
			exposureSets[index] = m_Device->createBindingSet(exposure, m_ExposureBindingLayout);
			nvrhi::BindingSetDesc bloom;
			bloom.bindings = {
				nvrhi::BindingSetItem::Texture_SRV(0, textures[index]),
				nvrhi::BindingSetItem::Sampler(0, m_LinearClampSampler),
				nvrhi::BindingSetItem::Texture_UAV(0, m_BloomTexture, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(0, 1, 0, 1)),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_ExposureBuffer),
				nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::BloomParameters))
			};
			bloomSets[index] = m_Device->createBindingSet(bloom, m_BloomBindingLayout);
			nvrhi::BindingSetDesc tonemap;
			tonemap.bindings = {
				nvrhi::BindingSetItem::Texture_SRV(0, textures[index]),
				nvrhi::BindingSetItem::Sampler(0, m_PointClampSampler),
				nvrhi::BindingSetItem::Texture_SRV(1, m_BloomTexture, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(0, 1, 0, 1)),
				nvrhi::BindingSetItem::Sampler(1, m_LinearClampSampler),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(2, m_ExposureBuffer),
				nvrhi::BindingSetItem::ConstantBuffer(0, m_TonemapConstantBuffer)
			};
			tonemapSets[index] = m_Device->createBindingSet(tonemap, m_TonemapBindingLayout);
			created = resolveSets[index] && exposureSets[index] && bloomSets[index] && tonemapSets[index];
		}
		if (!created)
		{
			// Nothing used them yet: they go with their handles.
			m_Errors.Report(fmt::format("failed to create the temporal anti-aliasing history for a {}x{} viewport; drawing with FXAA", width, height));
			return false;
		}
		m_HistoryTextures = std::move(textures);
		m_HistoryIndex = 0;
		m_TemporalResolveSets = std::move(resolveSets);
		m_TemporalExposureSets = std::move(exposureSets);
		m_TemporalBloomSets = std::move(bloomSets);
		m_TemporalTonemapSets = std::move(tonemapSets);
		return true;
	}

	void SceneRenderer::ResolveTemporal(nvrhi::ICommandList* commandList, const TemporalAntiAliasingSettings& settings, const glm::vec4& previousForward,
		float previousDepthOffset)
	{
		// Fields the settings do not use are 0 (normalized), so equal settings give equal bytes.
		RenderData::TemporalParameters parameters = {};
		parameters.CurrentWeight = 1.0f / static_cast<float>(m_TemporalFrames);
		parameters.MinWeight = 1.0f / static_cast<float>(settings.HistoryFrames);
		parameters.MotionWeightScale = settings.MotionResponse;
		parameters.MaxMotionWeight = settings.MaxMotionWeight;
		parameters.HistoryScale = parameters.CurrentWeight < 1.0f ? m_PreExposure / m_HistoryPreExposure : 1.0f;
		parameters.InversePreExposure = 1.0f / m_PreExposure;
		parameters.ClampMode = static_cast<uint32_t>(settings.HistoryClamp);
		parameters.ClipWidth = settings.ClipWidth;
		parameters.TransparentWeight = settings.TransparentWeight;
		parameters.ResampleWeight = settings.ResampleWeight;
		parameters.ReactiveMask = m_ReactiveFrame ? 1u : 0u;
		if (settings.DisocclusionRejection)
		{
			parameters.DisocclusionThreshold = settings.DisocclusionThreshold;
			parameters.PreviousDepthOffset = previousDepthOffset;
			parameters.PreviousForward = previousForward;
		}
		m_HistoryPreExposure = m_PreExposure;
		nvrhi::ComputeState state;
		// Where the frame shows planes the resolve follows their images; without a binding set for it (reported) the surfaces alone.
		nvrhi::IBindingSet* planar = m_PlanarFrame ? GetPlanarTemporalSet(m_HistoryIndex) : nullptr;
		state.pipeline = planar ? m_PlanarTemporalPipeline : m_TemporalPipeline;
		state.bindings = { planar ? planar : m_TemporalResolveSets[m_HistoryIndex].Get() };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch(DispatchGroups(m_ViewportSize.x), DispatchGroups(m_ViewportSize.y), 1);
		m_HistoryIndex = 1 - m_HistoryIndex;
	}

	SceneRenderer::ShadowMapLayer SceneRenderer::GetShadowMapLayer(uint32_t cascade) const
	{
		if (cascade >= m_ShadowMapLayers)
			return {};
		const ShadowMapPlace place = ShadowCascades::GetMapPlace(cascade, m_ShadowMapNearLayers);
		return ShadowMapLayer { m_ShadowMaps[place.Texture].Get(), place.Layer };
	}

	std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures> SceneRenderer::GetBoundShadowMaps() const
	{
		nvrhi::ITexture* first = m_ShadowMaps[0] ? m_ShadowMaps[0].Get() : m_DummyShadowMap.Get();
		return { first, m_ShadowMaps[1] ? m_ShadowMaps[1].Get() : first };
	}

	std::pair<uint32_t, uint32_t> SceneRenderer::GetShadowMapCascades(uint32_t texture) const
	{
		const uint32_t nearCascades = std::min(m_CascadeCount, m_ShadowMapNearLayers);
		return texture == 0 ? std::pair { 0u, nearCascades } : std::pair { m_ShadowMapNearLayers, m_CascadeCount - nearCascades };
	}

	void SceneRenderer::ClearShadowMapLayers(nvrhi::ICommandList* commandList, uint32_t cascadeMask)
	{
		const uint32_t allLayers = (1u << m_ShadowMapLayers) - 1u;
		if ((cascadeMask & allLayers) == allLayers)
		{
			// Whole textures: one clear each.
			for (const nvrhi::TextureHandle& shadowMap : m_ShadowMaps)
			{
				if (shadowMap)
					commandList->clearDepthStencilTexture(shadowMap, nvrhi::AllSubresources, true, 0.0f, false, 0);
			}
			return;
		}
		for (uint32_t cascade = 0; cascade < m_ShadowMapLayers; cascade++)
		{
			if ((cascadeMask & (1u << cascade)) == 0)
				continue;
			const ShadowMapLayer layer = GetShadowMapLayer(cascade);
			commandList->clearDepthStencilTexture(layer.Texture, nvrhi::TextureSubresourceSet(0, 1, layer.Layer, 1), true, 0.0f, false, 0);
		}
	}

	bool SceneRenderer::CreateShadowMapTextures(uint32_t size, uint32_t layers, uint32_t nearLayers, ShadowMapTextures& outMaps)
	{
		outMaps = {};
		nvrhi::TextureDesc desc;
		desc.width = size;
		desc.height = size;
		desc.dimension = nvrhi::TextureDimension::Texture2DArray;
		desc.format = c_ShadowMapFormat;
		desc.isRenderTarget = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		ShadowMapTextures maps;
		desc.arraySize = nearLayers;
		desc.debugName = m_Specification.DebugName + ".ShadowMap";
		maps[0] = m_Device->createTexture(desc);
		if (!maps[0])
			return false;
		if (nearLayers < layers)
		{
			if (m_Specification.MaxSecondShadowMapSize != 0 && size > m_Specification.MaxSecondShadowMapSize)
				return false;
			desc.arraySize = layers - nearLayers;
			desc.debugName = m_Specification.DebugName + ".ShadowMapFar";
			maps[1] = m_Device->createTexture(desc);
			if (!maps[1])
				return false;
		}
		outMaps = std::move(maps);
		return true;
	}

	bool SceneRenderer::EnsureShadowMap()
	{
		if (m_ShadowMaps[0])
			return true;

		// A layer per cascade the quality draws (a renderer drawing one cascade, thumbnails, keeps a quarter of four).
		const uint32_t layers = m_Specification.Quality.ShadowCascades;
		uint32_t size = m_RequestedShadowMapSize;
		uint32_t nearLayers = ShadowCascades::GetNearMapLayers(size, layers, m_Specification.ShadowMapByteLimit);
		ShadowMapTextures shadowMaps;
		bool created = CreateShadowMapTextures(size, layers, nearLayers, shadowMaps);
		// Large sizes (Ultra's 8192: 1.25 GiB for five layers) may not fit the device's memory: half the size each way, down to
		// 1024, rather than no shadows, for every cascade (either texture's failure is both's). The size made is the one every
		// reader uses until a resize or a change of the resolution tries the requested one again.
		while (!created && size > c_MinFallbackShadowMapSize)
		{
			size /= 2;
			nearLayers = ShadowCascades::GetNearMapLayers(size, layers, m_Specification.ShadowMapByteLimit);
			created = CreateShadowMapTextures(size, layers, nearLayers, shadowMaps);
		}
		if (!created)
			return false;
		if (size != m_RequestedShadowMapSize && !m_ShadowMapFallbackReported)
		{
			m_ShadowMapFallbackReported = true;
			m_Errors.Report(fmt::format("the {}-texel sun shadow cascades could not be allocated; using {}", m_RequestedShadowMapSize, size));
		}
		m_ShadowMapSize = size;

		std::vector<nvrhi::FramebufferHandle> framebuffers;
		for (uint32_t cascade = 0; cascade < layers; cascade++)
		{
			nvrhi::FramebufferDesc framebuffer;
			const ShadowMapPlace place = ShadowCascades::GetMapPlace(cascade, nearLayers);
			framebuffer.setDepthAttachment(nvrhi::FramebufferAttachment().setTexture(shadowMaps[place.Texture]).setArraySlice(place.Layer));
			framebuffers.push_back(m_Device->createFramebuffer(framebuffer));
			if (!framebuffers.back())
				return false;
		}
		// The cascades' depth ranges, which the filter needs: without them, no shadows.
		if (!CreateShadowRanges(shadowMaps, size, layers, nearLayers))
			return false;
		m_ShadowMaps = std::move(shadowMaps);
		m_ShadowMapLayers = layers;
		m_ShadowMapNearLayers = nearLayers;
		m_ShadowFramebuffers = std::move(framebuffers);
		// Without the cascades' pyramids the cascades are drawn whole (no occlusion culling): a limitation, not a failure.
		if (!EnsureShadowPyramid())
			ST_CORE_WARN("{}: the shadow cascades' depth pyramids could not be created; the cascades are not occlusion culled", m_Specification.DebugName);
		return true;
	}

	nvrhi::ITexture* SceneRenderer::GetBoundScreenShadows() const
	{
		return m_ScreenShadowTextures[0] ? m_ScreenShadowTextures[0].Get() : Renderer::GetWhiteTexture();
	}

	void SceneRenderer::AddShadowRangePipelines(PipelineRequests& pipelines)
	{
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			nvrhi::BindingLayoutItem::Texture_SRV(0),
			nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::Sampler(0),
			nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::ShadowRangeParameters))
		};
		m_ShadowRangeLayout = Renderer::GetPipelines().GetBindingLayout(layout);
		AddComputePipeline(pipelines, "Scene/ShadowRanges.comp", m_ShadowRangeLayout, m_ShadowRangePipeline);
		AddComputePipeline(pipelines, "Scene/ShadowRangesDownsample.comp", m_ShadowRangeLayout, m_ShadowRangeDownsamplePipeline);
	}

	bool SceneRenderer::CreateShadowRanges(const ShadowMapTextures& shadowMaps, uint32_t size, uint32_t layers, uint32_t nearLayers)
	{
		if (!m_ShadowRangePipeline)
		{
			PipelineRequests pipelines;
			AddShadowRangePipelines(pipelines);
			const bool created = pipelines.Create(Renderer::GetPipelines());
			ST_CORE_VERIFY(created, "SceneRenderer: failed to create the shadow ranges' pipelines");
		}
		nvrhi::TextureDesc desc;
		desc.width = std::max((size + RenderData::c_ShadowRangeCellTexels - 1) / RenderData::c_ShadowRangeCellTexels, 1u);
		desc.height = desc.width;
		desc.arraySize = layers;
		desc.mipLevels = RenderData::c_ShadowRangeLevels;
		desc.dimension = nvrhi::TextureDimension::Texture2DArray;
		desc.format = nvrhi::Format::R32_UINT;
		desc.isUAV = true;
		desc.debugName = m_Specification.DebugName + ".ShadowRanges";
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		nvrhi::TextureHandle ranges = m_Device->createTexture(desc);
		if (!ranges)
			return false;
		const auto createSet = [this](const nvrhi::BindingSetItem& source, const nvrhi::BindingSetItem& destination)
		{
			nvrhi::BindingSetDesc set;
			set.bindings = { source, destination, nvrhi::BindingSetItem::Sampler(0, m_PointClampSampler),
				nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::ShadowRangeParameters)) };
			return m_Device->createBindingSet(set, m_ShadowRangeLayout);
		};
		// Level 0 reads the shadow maps: a set per texture, whose layers it writes to their cascades' ranges alone (so the two
		// dispatches write apart, and need no barrier between them).
		std::array<nvrhi::BindingSetHandle, ShadowCascades::c_MapTextures> mapSets;
		for (uint32_t texture = 0; texture < mapSets.size(); texture++)
		{
			if (!shadowMaps[texture])
				continue;
			const uint32_t first = texture == 0 ? 0u : nearLayers;
			const uint32_t count = texture == 0 ? nearLayers : layers - nearLayers;
			mapSets[texture] = createSet(nvrhi::BindingSetItem::Texture_SRV(0, shadowMaps[texture], nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(0, 1, 0, count)),
				nvrhi::BindingSetItem::Texture_UAV(0, ranges, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(0, 1, first, count)));
			if (!mapSets[texture])
				return false;
		}
		// A set per level after it, over every layer (a dispatch builds the level of each cascade).
		std::vector<nvrhi::BindingSetHandle> sets;
		for (uint32_t level = 1; level < RenderData::c_ShadowRangeLevels; level++)
		{
			sets.push_back(createSet(nvrhi::BindingSetItem::Texture_SRV(0, ranges, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(level - 1, 1, 0, layers)),
				nvrhi::BindingSetItem::Texture_UAV(0, ranges, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(level, 1, 0, layers))));
			if (!sets.back())
				return false;
		}
		m_ShadowRanges = std::move(ranges);
		m_ShadowRangeMapSets = std::move(mapSets);
		m_ShadowRangeSets = std::move(sets);
		return true;
	}

	void SceneRenderer::BuildShadowRanges(nvrhi::ICommandList* commandList, uint32_t layerMask)
	{
		if (layerMask == 0)
			return;
		commandList->beginMarker("ShadowRanges");
		// Level by level, every layer of the mask in one dispatch (level 0: one per depth texture); NVRHI places the barriers between
		// the levels (each reads the one below through its own binding set).
		glm::uvec2 source(m_ShadowMapSize);
		glm::uvec2 destination(std::max((m_ShadowMapSize + RenderData::c_ShadowRangeCellTexels - 1) / RenderData::c_ShadowRangeCellTexels, 1u));
		const auto dispatch = [&](nvrhi::IComputePipeline* pipeline, nvrhi::IBindingSet* set, uint32_t layers, uint32_t mask)
		{
			nvrhi::ComputeState state;
			state.pipeline = pipeline;
			state.bindings = { set };
			commandList->setComputeState(state);
			RenderData::ShadowRangeParameters parameters = {};
			parameters.SourceSize = source;
			parameters.DestinationSize = destination;
			parameters.LayerMask = mask;
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch((destination.x + 7) / 8, (destination.y + 7) / 8, layers);
		};
		for (uint32_t texture = 0; texture < m_ShadowRangeMapSets.size(); texture++)
		{
			const auto [first, count] = GetShadowMapCascades(texture);
			const uint32_t mask = (layerMask >> first) & ((1u << count) - 1u);
			if (mask != 0)
				dispatch(m_ShadowRangePipeline, m_ShadowRangeMapSets[texture], count, mask);
		}
		for (const nvrhi::BindingSetHandle& set : m_ShadowRangeSets)
		{
			source = destination;
			destination = glm::max((destination + 1u) / 2u, glm::uvec2(1));
			dispatch(m_ShadowRangeDownsamplePipeline, set, m_CascadeCount, layerMask);
		}
		commandList->endMarker();
	}

	void SceneRenderer::ReleaseShadowMap()
	{
		std::vector<nvrhi::ResourceHandle> released;
		auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		for (nvrhi::TextureHandle& shadowMap : m_ShadowMaps)
			release(shadowMap);
		for (nvrhi::FramebufferHandle& framebuffer : m_ShadowFramebuffers)
			release(framebuffer);
		m_ShadowFramebuffers.clear();
		release(m_ShadowRanges);
		for (nvrhi::BindingSetHandle& set : m_ShadowRangeMapSets)
			release(set);
		for (nvrhi::BindingSetHandle& set : m_ShadowRangeSets)
			release(set);
		m_ShadowRangeSets.clear();
		m_ShadowMapLayers = 0;
		m_ShadowMapNearLayers = 0;
		release(m_ShadowPyramid);
		for (nvrhi::BindingSetHandle& set : m_ShadowPyramidMapSets)
			release(set);
		for (nvrhi::BindingSetHandle& set : m_ShadowPyramidSets)
			release(set);
		m_ShadowPyramidSets.clear();
		m_ShadowPyramidSize = 0;
		m_ShadowPyramidLevels = 0;
		release(m_CullBindingSet); // References the pyramids
		// The screen-space shadows' evaluation reads the cascades and their ranges: made again by the next frame with them, also
		// when a new texture gets a released one's address.
		release(m_ScreenShadowSet);
		m_ScreenShadowBoundMaps = {};
		m_ScreenShadowBoundRanges = nullptr;
		Renderer::ReleaseDeferred(std::move(released));
		InvalidateShadowCache();
		// The scene's binding sets, which read the cascades, are made again by the next frame's comparison, even when a new
		// texture gets the released one's address.
		m_BoundShadowMaps = {};
		m_BoundShadowRanges = nullptr;
		// The cascades' occlusion culling starts again: its history named the released layers.
		m_ShadowOcclusionPays = false;
		m_ShadowOcclusionRender = 0;
		m_ShadowOcclusionWait = ShadowCascades::c_MinOcclusionWait;
		m_ResetVisibility = true;
	}

	uint32_t SceneRenderer::ResolveShadowMapSize(const RendererQualitySettings& quality) const
	{
		uint32_t size = std::min(RendererQuality::ResolveShadowMapSize(quality.ShadowResolution, m_ViewportSize.y), RendererQuality::c_MaxShadowMapSize);
		size = std::min(size, ShadowAtlasAllocator::FloorPowerOfTwo(Renderer::GetGraphicsDevice().GetInfo().MaxTextureDimension2D));
		if (m_Specification.MaxShadowMapSize != 0)
			size = std::min(size, ShadowAtlasAllocator::FloorPowerOfTwo(std::max(m_Specification.MaxShadowMapSize, c_MinShadowMapSizeLimit)));
		return size;
	}

	void SceneRenderer::UpdateShadowMapSize()
	{
		const uint32_t size = ResolveShadowMapSize(m_Specification.Quality);
		if (size == m_RequestedShadowMapSize && size == m_ShadowMapSize)
			return;
		ReleaseShadowMap();
		m_RequestedShadowMapSize = size;
		m_ShadowMapSize = size;
	}

	bool SceneRenderer::SetQuality(const RendererQualitySettings& requested)
	{
		const RendererQualitySettings quality = RendererQuality::Clamp(requested);
		RendererQualitySettings& current = m_Specification.Quality;
		if (quality.HasSameKnobs(current))
		{
			current.Preset = quality.Preset;
			return false;
		}

		// The cascades: made again at the new size or layer count by the next frame with a shadowed sun.
		const uint32_t size = ResolveShadowMapSize(quality);
		const bool cascades = size != m_RequestedShadowMapSize || quality.ShadowCascades != current.ShadowCascades;
		if (cascades)
			ReleaseShadowMap();
		// The local shadows' atlas: made again at its new size; a new tile cap draws every light's views again at their sizes.
		const bool atlas = quality.LocalShadowAtlasSize != current.LocalShadowAtlasSize;
		if (atlas)
			ReleaseLocalShadowAtlas(quality.LocalShadowAtlasSize);
		else if (quality.LocalShadowMaxTile != current.LocalShadowMaxTile)
			ResetLocalShadows();
		// The environment: its prefiltered cube is made at the new size by the next frame with a sky (UpdateEnvironment), filtered
		// from the radiance cube in hand (or taken from a renderer of that size), so it keeps lighting the scene meanwhile. The
		// atmosphere's sets of maps are released instead: its next frame computes its environment at once, at the new size.
		const bool environment = quality.EnvironmentResolution != current.EnvironmentResolution;
		// Screen-space reflections: the next frame that traces them makes the new mode's targets (none at Off).
		const bool reflections = quality.Reflections != current.Reflections;
		// Reflection probes: nothing to release. The next gather with a probe in view makes cubes of the new size beside the old
		// ones, which keep shading until the captures in view are converted into the new ones (m_ReflectionProbesNext): a capture
		// that dropped to its tail streams in whole first, and the boxes are never lit by the sky meanwhile.
		std::vector<nvrhi::ResourceHandle> released;
		if (reflections)
			ReleaseScreenReflections(released);
		// The motion blur's and the depth of field's targets, when rows turn them off (the players' Motion blur or Depth of field,
		// or no motion blur samples): their memory is free at once, as the rows' estimates say (RendererQuality::RowTraits),
		// not at the next resize. A row that turns them on again has the next frame that blurs or focuses make them.
		if (quality.MotionBlurQuality == MotionBlurSamples::Off || quality.MotionBlur == SceneEffectChoice::Off)
			ReleaseMotionBlurTargets(released);
		if (quality.DepthOfField == SceneEffectChoice::Off)
			ReleaseDepthOfFieldTargets(released);
		// The depth's levels ambient occlusion reads from Medium on, in views tall enough for it: likewise.
		if (!RendererQuality::GetAmbientOcclusionSamples(quality.AmbientOcclusionQuality).ReadsDepthLevels(m_ViewportSize.y))
			ReleaseAmbientOcclusionDepth(released);
		// Global illumination: released at once on a new layout (or Off); the next frame that wants it starts the clipmap over. A view
		// that does not wait for the new layout's pipelines keeps drawing with the old one until they are there (WaitForPipelines).
		if (quality.GlobalIllumination != current.GlobalIllumination && m_GI && (m_Specification.WaitForPipelines || quality.GlobalIllumination == GlobalIlluminationLevel::Off))
			ReleaseGlobalIllumination(released);
		Renderer::ReleaseDeferred(std::move(released));

		current = quality;
		if (cascades)
		{
			m_RequestedShadowMapSize = size;
			m_ShadowMapSize = size;
		}
		if (environment && m_Atmosphere)
			ReleaseAtmosphereEnvironment();
		if (!cascades && !atlas && !environment && !reflections)
			return false;
		ResetHistory();
		return true;
	}

	void SceneRenderer::ReleaseAtmosphereEnvironment()
	{
		std::vector<nvrhi::ResourceHandle> released;
		auto release = [&released](const EnvironmentMaps& maps)
		{
			for (const nvrhi::TextureHandle& texture : { maps.Cube, maps.Irradiance, maps.Prefiltered })
			{
				if (texture)
					released.emplace_back(texture.Get());
			}
		};
		if (m_Environment && m_Environment->Atmosphere)
		{
			release(*m_Environment);
			m_Environment = nullptr;
		}
		// The spare and refreshing maps are of the old size too: without them the next frame computes the first environment at
		// once, at the new size.
		if (m_Atmosphere)
		{
			for (std::optional<EnvironmentMaps>* maps : { &m_Atmosphere->Refresh, &m_Atmosphere->Spare })
			{
				if (*maps)
					release(**maps);
				maps->reset();
			}
		}
		Renderer::ReleaseDeferred(std::move(released));
	}

	void SceneRenderer::InvalidateShadowCache()
	{
		m_ShadowCacheValid = 0;
		m_ShadowCachePending = false;
		m_ShadowCacheKeys = {};
		m_ShadowCachePendingKeys = {};
		m_ShadowCacheContent = {};
		m_ShadowCachePendingContent = {};
		m_ShadowCacheBounds.clear();
		m_ShadowCacheProxyVersion = 0;
	}

	uint32_t SceneRenderer::SelectLOD(const Mesh& mesh, const Submesh& submesh, float screenFraction) const
	{
		return LODSelection::SelectLOD(submesh, mesh.GetBounds(), screenFraction, m_LODCriteria);
	}

	LODCriteria SceneRenderer::GetLODCriteria() const
	{
		const float height = static_cast<float>(m_ViewportSize.y);
		return LODCriteria { m_Specification.LODThreshold, LODSelection::GetErrorThreshold(m_Specification.Quality.LODErrorPixels, height), height };
	}

	float SceneRenderer::GetScreenFraction(const SceneCamera& camera, const glm::vec3& center, float radius)
	{
		return LODSelection::GetScreenFraction(camera, center, radius);
	}

	bool SceneRenderer::UsesIndirectDraws() const
	{
		// One indirect call per bucket needs several draws per call and draws that set their first instance (the draw list
		// offset of their batch); without them, each batch is a direct draw (the bucket's state is still set once).
		const GraphicsDeviceInfo& info = Renderer::GetGraphicsDevice().GetInfo();
		return m_Specification.IndirectMode != IndirectDrawMode::PerDraw && info.SupportsMultiDrawIndirect && info.SupportsDrawIndirectFirstInstance;
	}

	void SceneRenderer::BuildDrawArguments()
	{
		m_DrawArgumentsBuild.clear();
		const auto append = [this](const SceneDrawBatch& batch)
		{
			const GeometryAllocation& geometry = m_FrameGeometry[batch.MeshSlot];
			const Submesh& submesh = m_FrameMeshes[batch.MeshSlot]->GetSubmeshes()[batch.SubmeshIndex];
			const MeshLOD& lod = submesh.LODs[batch.LOD];
			nvrhi::DrawIndexedIndirectArguments arguments;
			arguments.indexCount = lod.IndexCount;
			arguments.instanceCount = batch.InstanceCount;
			arguments.startIndexLocation = geometry.FirstIndex + lod.IndexOffset;
			arguments.baseVertexLocation = static_cast<int32_t>(geometry.FirstVertex + submesh.BaseVertex);
			arguments.startInstanceLocation = batch.FirstInstance;
			m_DrawArgumentsBuild.push_back(arguments);
		};
		// Opaque batches (the prepass and the opaque pass draw them alike), transparent ones, the shadow batches, the selection
		// mask's, then the local shadow views'.
		for (const SceneDrawBatch& batch : m_OpaqueBatches)
			append(batch);
		for (const SceneDrawBatch& batch : m_TransparentBatches)
			append(batch);
		for (const SceneDrawBatch& batch : m_ShadowBatches)
			append(batch);
		for (const SceneDrawBatch& batch : m_SelectionBatches)
			append(batch);
		for (const SceneDrawBatch& batch : m_LocalShadowBatches)
			append(batch);
	}

	void SceneRenderer::DrawBuckets(nvrhi::ICommandList* commandList, nvrhi::GraphicsState& state, std::span<const SceneDrawBatch> batches, uint32_t firstArgument,
		const std::function<PipelineKey(const SceneDrawBatch&)>& getKey, const std::function<void(const SceneDrawBatch&, nvrhi::GraphicsState&)>& prepareState,
		const std::function<void(const SceneDrawBatch&)>& afterState)
	{
		const GeometryPool& pool = *Renderer::GetGeometryPool();
		const bool indirect = UsesIndirectDraws();
		state.indexBuffer = nvrhi::IndexBufferBinding { pool.GetIndexBuffer(), nvrhi::Format::R32_UINT, 0 };
		state.indirectParams = indirect ? m_DrawArgumentBuffer.Get() : nullptr;
		size_t first = 0;
		while (first < batches.size())
		{
			// A bucket: the batches up to the next change of pipeline state or vertex arena (and, for shadows, of cascade).
			const SceneDrawBatch& head = batches[first];
			const PipelineKey key = getKey(head);
			const GeometryArena arena = m_FrameGeometry[head.MeshSlot].Arena;
			size_t end = first + 1;
			while (end < batches.size() && getKey(batches[end]) == key && m_FrameGeometry[batches[end].MeshSlot].Arena == arena && batches[end].Cascade == head.Cascade)
				end++;

			state.pipeline = GetScenePipeline(key);
			state.vertexBuffers = {
				nvrhi::VertexBufferBinding { pool.GetPositionBuffer(arena), 0, 0 },
				nvrhi::VertexBufferBinding { pool.GetAttributeBuffer(arena), 1, 0 }
			};
			if (key.Skinned)
				state.vertexBuffers.push_back(nvrhi::VertexBufferBinding { pool.GetSkinBuffer(), 2, 0 });
			if (prepareState)
				prepareState(head, state);
			commandList->setGraphicsState(state);
			if (afterState)
				afterState(head);
			if (indirect)
			{
				// Calls of at most the device's (or the specification's) draws each.
				const size_t maxDraws = GetMaxDrawsPerIndirectCall();
				for (size_t call = first; call < end;)
				{
					const size_t draws = std::min(maxDraws, end - call);
					commandList->drawIndexedIndirect(static_cast<uint32_t>((firstArgument + call) * sizeof(nvrhi::DrawIndexedIndirectArguments)),
						static_cast<uint32_t>(draws));
					m_Stats.DrawCommands++;
					call += draws;
				}
			}
			else
			{
				for (size_t index = first; index < end; index++)
				{
					// The frame's arguments: the upload made them what the argument buffer holds (m_DrawArguments).
					const nvrhi::DrawIndexedIndirectArguments& arguments = m_DrawArguments[firstArgument + index];
					nvrhi::DrawArguments draw;
					draw.vertexCount = arguments.indexCount;
					draw.instanceCount = arguments.instanceCount;
					draw.startIndexLocation = arguments.startIndexLocation;
					draw.startVertexLocation = static_cast<uint32_t>(arguments.baseVertexLocation);
					draw.startInstanceLocation = arguments.startInstanceLocation;
					commandList->drawIndexed(draw);
					m_Stats.DrawCommands++;
				}
			}
			first = end;
		}
	}

	void SceneRenderer::DrawShadows(nvrhi::ICommandList* commandList, uint32_t cascadeCount)
	{
		ClearShadowMapLayers(commandList, ~0u);
		const float mapSize = static_cast<float>(m_ShadowMapSize);
		// Batches are sorted by cascade first: the ones of cascades beyond the count (none) end the list.
		size_t count = 0;
		while (count < m_ShadowBatches.size() && m_ShadowBatches[count].Cascade < cascadeCount)
			count++;
		nvrhi::GraphicsState state;
		state.viewport.addViewportAndScissorRect(nvrhi::Viewport(mapSize, mapSize));
		state.bindings = { m_ShadowBindingSet, Renderer::GetBindlessTextures().GetTable(), m_ShadowPushBindingSet };
		const uint32_t firstArgument = static_cast<uint32_t>(m_OpaqueBatches.size() + m_TransparentBatches.size());
		// Each bucket draws into its cascade's layer, which the vertex shader also learns (a push constant after the state).
		DrawBuckets(commandList, state, std::span<const SceneDrawBatch>(m_ShadowBatches.data(), count), firstArgument,
			[](const SceneDrawBatch& batch)
			{
				PipelineKey key { batch.AlphaMask ? Pass::ShadowMasked : Pass::Shadow, batch.DoubleSided, batch.Mirrored, batch.Skinned };
				key.BoxProjected = batch.BoxProjected;
				return key;
			},
			[this](const SceneDrawBatch& batch, nvrhi::GraphicsState& bucketState) { bucketState.framebuffer = m_ShadowFramebuffers[batch.Cascade]; },
			[commandList](const SceneDrawBatch& batch)
			{
				const uint32_t cascade = batch.Cascade;
				commandList->setPushConstants(&cascade, sizeof(cascade));
			});
	}

	bool SceneRenderer::EnsureBufferCapacity(nvrhi::BufferHandle& buffer, size_t elementCount, size_t elementSize, const char* name, bool& outRecreated, BufferKind kind)
	{
		const uint64_t required = std::max<uint64_t>(elementCount, 1) * elementSize;
		if (buffer && buffer->getDesc().byteSize >= required)
			return true;

		// Grow geometrically so a slowly growing scene does not reallocate every frame.
		uint64_t capacity = buffer ? buffer->getDesc().byteSize : elementSize * 64;
		while (capacity < required)
			capacity *= 2;

		nvrhi::BufferDesc desc;
		desc.byteSize = capacity;
		desc.debugName = m_Specification.DebugName + "." + name;
		switch (kind)
		{
			case BufferKind::Vertex:
				desc.isVertexBuffer = true;
				desc.initialState = nvrhi::ResourceStates::VertexBuffer;
				break;
			case BufferKind::IndirectArguments:
				desc.isDrawIndirectArgs = true;
				desc.initialState = nvrhi::ResourceStates::IndirectArgument;
				break;
			case BufferKind::Structured:
				desc.structStride = static_cast<uint32_t>(elementSize);
				desc.initialState = nvrhi::ResourceStates::ShaderResource;
				break;
			case BufferKind::StructuredUAV:
				desc.structStride = static_cast<uint32_t>(elementSize);
				desc.canHaveUAVs = true;
				desc.initialState = nvrhi::ResourceStates::ShaderResource;
				break;
			case BufferKind::IndirectArgumentsUAV:
				desc.structStride = static_cast<uint32_t>(elementSize);
				desc.canHaveUAVs = true;
				desc.isDrawIndirectArgs = true;
				desc.initialState = nvrhi::ResourceStates::IndirectArgument;
				break;
		}
		desc.keepInitialState = true;
		nvrhi::BufferHandle created = m_Device->createBuffer(desc);
		if (!created)
		{
			m_Errors.Report(fmt::format("failed to allocate the {} buffer ({} bytes)", name, capacity));
			return false;
		}
		// Frames in flight may still read the replaced buffer.
		if (buffer)
			Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(buffer.Get()) });
		buffer = created;
		outRecreated = true;
		return true;
	}

	void SceneRenderer::SetViewportSize(uint32_t width, uint32_t height)
	{
		if (width == m_ViewportSize.x && height == m_ViewportSize.y)
			return;
		m_ViewportSize = { width, height };
		m_TargetsValid = false;
		m_HasRenderedFrame = false;
		if (width == 0 || height == 0)
		{
			// Released altogether (a capture renderer between pictures, the editor's hidden Game view): the probes' cube array
			// and the sun's cascades too, which a resize keeps. A minimized window never gets here: the application skips its
			// frames, and its renderers keep what they hold.
			ReleaseRenderTargets();
			ReleaseRayTracing();
			ReleaseReflectionProbes();
			ReleaseShadowMap();
			for (PlanarView& view : m_PlanarViews)
				view.Renderer->SetViewportSize(0, 0); // Until the next frame (EnsurePlanarViews)
			std::vector<nvrhi::ResourceHandle> released;
			ReleaseLightingViewResources(released);
			Renderer::ReleaseDeferred(std::move(released));
			return;
		}

		const uint32_t limit = Renderer::GetGraphicsDevice().GetInfo().MaxTextureDimension2D;
		if (width > limit || height > limit)
		{
			ReleaseRenderTargets();
			m_Errors.Report(fmt::format("viewport size {}x{} exceeds the device's texture size limit ({})", width, height, limit));
			return;
		}
		m_TargetsValid = CreateRenderTargets();
		// The cascades follow the rows (Auto) and try a size an allocation failed at again.
		UpdateShadowMapSize();
	}

	void SceneRenderer::ReleaseRenderTargets()
	{
		// Submitted frames may still use the targets. NVRHI keeps alive what their command lists reference, but not the
		// textures they only cleared (in a view where nothing is drawn, the entity IDs are only cleared): the deferred
		// release keeps everything until the GPU is done with it.
		std::vector<nvrhi::ResourceHandle> released;
		auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		release(m_DepthTexture);
		release(m_NormalTexture);
		release(m_EntityIDTexture);
		ReleaseGlobalIllumination(released);
		ReleasePathTracing(released);
		release(m_HDRTexture);
		release(m_ReactiveTexture);
		release(m_OutputTexture);
		ReleaseAmbientOcclusionTargets(released);
		release(m_PrepassFramebuffer);
		release(m_ForwardFramebuffer);
		release(m_GlassFramebuffer);
		release(m_EffectFramebuffer);
		release(m_OutputFramebuffer);
		ReleasePostTargets(released);
		release(m_SceneBindingSet); // References the ambient occlusion texture
		release(m_ShadowBindingSet);
		// The GPU-driven path's copies of both reference the same targets, and the scene's the cascades and the local shadows'
		// atlas: kept, they would keep all of it alive after a zero viewport released it, until the renderer's next GPU-driven
		// frame (a hidden Game view's: once it shows again). The next frame makes the four again (m_SceneBindingSet is null).
		release(m_GPUSceneBindingSet);
		release(m_GPUShadowBindingSet);
		release(m_OverlayFramebuffer);
		release(m_CopyBindingSet);
		release(m_OutlineBindingSet); // References the entity-ID texture
		release(m_SelectionMaskTexture);
		release(m_SelectionMaskFramebuffer);
		release(m_OutlineMaskBindingSet);
		release(m_StatusTintBindingSet); // Likewise
		release(m_DepthPyramid);
		for (nvrhi::BindingSetHandle& set : m_DepthPyramidSets)
			release(set);
		m_DepthPyramidSets.clear();
		m_DepthPyramidLevels = 0;
		release(m_CullBindingSet); // References the depth pyramid
		// The motion history goes with the targets: the next frame that asks starts without one.
		release(m_VelocityTexture);
		release(m_MotionPrepassFramebuffer);
		release(m_GlassMotionFramebuffer);
		release(m_MotionViewBindingSet);
		ReleaseScreenShadowTargets(released);
		ReleaseAreaShadowMasks(released);
		// The shadows debug view's binding sets name the depth (its buffers and readbacks stay with the renderer).
		release(m_ShadowViewBindingSet);
		release(m_ShadowViewCountBindingSet);
		// The lighting views' bindings name the HDR target and the depth.
		release(m_LightingOverlayBindingSet);
		release(m_LightingStatsBindingSet);
		m_LightingStatsIrradiance = nullptr;
		// Screen-space reflections' targets (made again by the next frame that traces them).
		ReleaseScreenReflections(released);
		ReleasePlanarSurfaces(released);
		// The scene-color copy (made again by the next frame that draws glass).
		release(m_SceneColorTexture);
		for (nvrhi::BindingSetHandle& set : m_SceneColorSets)
			release(set);
		m_SceneColorSets.clear();
		release(m_PreviousInstances);
		release(m_PreviousPalette);
		release(m_GrownPreviousInstances);
		release(m_GrownPreviousPalette);
		release(m_MotionCopyListBuffer);
		for (nvrhi::BindingSetHandle& set : m_MotionCopySets)
			release(set);
		m_MotionCopyBound = {};
		m_MotionRender = 0;
		// The temporal history starts again at the new size.
		for (uint32_t index = 0; index < 2; index++)
		{
			release(m_HistoryTextures[index]);
			release(m_TemporalResolveSets[index]);
			release(m_TemporalExposureSets[index]);
			release(m_TemporalBloomSets[index]);
			release(m_TemporalTonemapSets[index]);
		}
		m_HistoryIndex = 0;
		m_TemporalResolved = false;
		m_TemporalFrames = 0;
		m_TemporalRender = 0;
		// The local shadows' atlas goes with them: the views are drawn again in a new one, of the quality's size (also after an
		// allocation made it smaller).
		release(m_LocalShadowAtlas);
		release(m_LocalShadowFramebuffer);
		ReleaseLocalShadowRanges(released); // Made with the atlas
		ResetLocalShadows();
		if (m_LocalShadowAllocator.GetAtlasSize() != m_Specification.Quality.LocalShadowAtlasSize)
			m_LocalShadowAllocator.Reset(m_Specification.Quality.LocalShadowAtlasSize, m_LocalShadowAllocator.GetMinTileSize());
		Renderer::ReleaseDeferred(std::move(released));
	}

	bool SceneRenderer::CreateRenderTargets()
	{
		ReleaseRenderTargets();
		const uint32_t width = m_ViewportSize.x;
		const uint32_t height = m_ViewportSize.y;
		const std::string& name = m_Specification.DebugName;
		auto fail = [&](const char* what)
		{
			ReleaseRenderTargets();
			m_Errors.Report(fmt::format("failed to create the {} for a {}x{} viewport", what, width, height));
			return false;
		};

		m_DepthTexture = CreateRenderTarget(m_Device, width, height, c_DepthFormat, name + ".Depth", true);
		m_NormalTexture = CreateRenderTarget(m_Device, width, height, c_NormalFormat, name + ".Normals", false);
		if (m_Specification.EntityIDs)
			m_EntityIDTexture = CreateRenderTarget(m_Device, width, height, c_EntityIDFormat, name + ".EntityIDs", false);
		m_HDRTexture = CreateRenderTarget(m_Device, width, height, c_HDRFormat, name + ".HDR", false);
		if (!m_EffectPasses.empty())
			m_ReactiveTexture = CreateRenderTarget(m_Device, width, height, c_ReactiveFormat, name + ".Reactive", false);
		if (!m_DepthTexture || !m_NormalTexture || (m_Specification.EntityIDs && !m_EntityIDTexture) || !m_HDRTexture
			|| (!m_EffectPasses.empty() && !m_ReactiveTexture))
			return fail("render targets");
		if (!CreateAmbientOcclusionTargets(width, height))
			return fail("ambient occlusion targets");

		nvrhi::FramebufferDesc prepassDesc;
		prepassDesc.addColorAttachment(m_NormalTexture);
		if (m_EntityIDTexture)
			prepassDesc.addColorAttachment(m_EntityIDTexture);
		prepassDesc.setDepthAttachment(m_DepthTexture);
		m_PrepassFramebuffer = m_Device->createFramebuffer(prepassDesc);
		m_ForwardFramebuffer = m_Device->createFramebuffer(nvrhi::FramebufferDesc()
			.addColorAttachment(m_HDRTexture)
			.setDepthAttachment(m_DepthTexture));
		nvrhi::FramebufferDesc glassDesc;
		glassDesc.addColorAttachment(m_HDRTexture);
		if (m_EntityIDTexture)
			glassDesc.addColorAttachment(m_EntityIDTexture);
		glassDesc.setDepthAttachment(m_DepthTexture);
		m_GlassFramebuffer = m_Device->createFramebuffer(glassDesc);
		// Effects test against the depth and may sample it while they draw (soft particles): attached read-only.
		if (!m_EffectPasses.empty())
		{
			m_EffectFramebuffer = m_Device->createFramebuffer(nvrhi::FramebufferDesc()
				.addColorAttachment(m_HDRTexture)
				.addColorAttachment(m_ReactiveTexture)
				.setDepthAttachment(nvrhi::FramebufferAttachment().setTexture(m_DepthTexture).setReadOnly(true)));
		}
		if (!m_PrepassFramebuffer || !m_ForwardFramebuffer || !m_GlassFramebuffer || (!m_EffectPasses.empty() && !m_EffectFramebuffer))
			return fail("framebuffers");
		if (!CreateDepthPyramid())
			return fail("depth pyramid");
		std::string failure;
		if (!m_Specification.HDROutputOnly && !CreatePostTargets(width, height, failure))
			return fail(failure.c_str());
		return true;
	}

	bool SceneRenderer::EnsureOutputTarget()
	{
		if (m_OutputTexture)
			return true;

		const uint32_t width = m_ViewportSize.x;
		const uint32_t height = m_ViewportSize.y;
		nvrhi::TextureHandle output = CreateRenderTarget(m_Device, width, height, c_OutputFormat, m_Specification.DebugName + ".Output", false);
		nvrhi::FramebufferHandle outputFramebuffer = output ? m_Device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(output)) : nullptr;
		// Overlays are drawn into the output texture, tested against the scene depth (which they never change).
		nvrhi::FramebufferHandle overlayFramebuffer = output ? m_Device->createFramebuffer(nvrhi::FramebufferDesc()
			.addColorAttachment(output)
			.setDepthAttachment(nvrhi::FramebufferAttachment().setTexture(m_DepthTexture).setReadOnly(true))) : nullptr;
		nvrhi::BindingSetHandle copyBindingSet;
		if (output)
		{
			nvrhi::BindingSetDesc copySet;
			copySet.bindings = { nvrhi::BindingSetItem::Texture_SRV(0, output), nvrhi::BindingSetItem::Sampler(0, m_PointClampSampler) };
			copyBindingSet = m_Device->createBindingSet(copySet, m_CopyBindingLayout);
		}
		if (!output || !outputFramebuffer || !overlayFramebuffer || !copyBindingSet)
		{
			// Nothing used them yet: they go with their handles.
			m_Errors.Report(fmt::format("failed to create the output texture for a {}x{} viewport", width, height));
			return false;
		}
		m_OutputTexture = std::move(output);
		m_OutputFramebuffer = std::move(outputFramebuffer);
		m_OverlayFramebuffer = std::move(overlayFramebuffer);
		m_CopyBindingSet = std::move(copyBindingSet);
		return true;
	}

	nvrhi::IShader* SceneRenderer::GetMaterialSpecialization(nvrhi::IShader* shader, uint32_t forms)
	{
		for (const MaterialSpecialization& known : m_MaterialShaders)
		{
			if (known.Base == shader && known.Forms == forms)
				return known.Shader;
		}
		// Include/MaterialTextures.slang's c_MaterialForms (specialization constant 0): the driver drops what a form does not have, so
		// that draws of other materials keep the registers they had.
		const nvrhi::ShaderSpecialization constant = nvrhi::ShaderSpecialization::UInt32(0, forms);
		nvrhi::ShaderHandle specialized = Renderer::GetPipelines().GetShaderSpecialization(shader, constant);
		ST_CORE_VERIFY(specialized, "SceneRenderer: failed to specialize '{}' for the material forms {}", shader->getDesc().debugName, forms);
		m_MaterialShaders.push_back({ shader, forms, specialized });
		return specialized;
	}

	nvrhi::IShader* SceneRenderer::GetClippedVertexShader(bool skinned, bool velocity)
	{
		static constexpr std::array<const char*, 4> s_Names = { "Scene/MeshClipped.vert", "Scene/MeshSkinnedClipped.vert", "Scene/MeshVelocityClipped.vert",
			"Scene/MeshSkinnedVelocityClipped.vert" };
		const size_t index = (skinned ? 1u : 0u) + (velocity ? 2u : 0u);
		nvrhi::ShaderHandle& shader = m_ClippedVertexShaders[index];
		if (!shader)
			shader = Renderer::GetShaderLibrary().Get(s_Names[index]);
		ST_CORE_VERIFY(shader, "SceneRenderer: shader {} is missing", s_Names[index]);
		return shader;
	}

	bool SceneRenderer::SetClipPlane(const SceneCamera& camera, const std::optional<SceneClipPlane>& plane)
	{
		m_ClipPlane.reset();
		if (!plane)
			return true;
		const glm::dvec3 normal(plane->Normal);
		const double length = glm::length(normal);
		const glm::dvec3 unit = length > 0.0 ? normal / length : glm::dvec3(0.0);
		const double distance = glm::dot(unit, glm::dvec3(camera.Position) - plane->Point);
		if (!(length > 0.0) || !std::isfinite(length) || !std::isfinite(distance))
		{
			m_Errors.Report("the frame's clip plane has no direction or is not finite");
			return false;
		}
		if (!Renderer::GetGraphicsDevice().GetInfo().SupportsClipDistance)
		{
			m_Errors.Report("a frame with a clip plane needs clip distances, which this device does not have");
			return false;
		}
		m_ClipPlane = glm::vec4(glm::vec3(unit), static_cast<float>(distance));
		return true;
	}

	Frustum SceneRenderer::GetCullFrustum(const SceneCamera& camera) const
	{
		Frustum frustum(camera.Projection * camera.View);
		if (m_ClipPlane)
		{
			// In world space, in double: the camera-relative plane moved by the camera. Bounds far from the origin are rounded, so
			// culling keeps a little more than the plane does; the clip distances cut exactly.
			const glm::dvec3 position(camera.Position);
			const double margin = c_ClipCullMargin + 1e-6 * glm::length(position);
			const double distance = static_cast<double>(m_ClipPlane->w) - glm::dot(glm::dvec3(glm::vec3(*m_ClipPlane)), position) + margin;
			frustum.ReplaceNearPlane(glm::vec4(glm::vec3(*m_ClipPlane), static_cast<float>(distance)));
		}
		return frustum;
	}

	Frustum SceneRenderer::GetRelativeCullFrustum(const SceneCamera& camera) const
	{
		Frustum frustum(camera.Projection * GetRelativeView(camera));
		if (m_ClipPlane)
			frustum.ReplaceNearPlane(*m_ClipPlane + glm::vec4(0.0f, 0.0f, 0.0f, c_ClipCullMargin));
		return frustum;
	}

	uint32_t SceneRenderer::GetSceneMaterialForms(const RenderSceneGPU& mirror)
	{
		return (mirror.HasBoxProjectedMaterials() ? RenderData::c_MaterialFormBox : 0u) | (mirror.HasRipplingMaterials() ? RenderData::c_MaterialFormRipples : 0u)
			| (mirror.HasCoatedMaterials() ? RenderData::c_MaterialFormCoat : 0u);
	}

	SceneLightingView SceneRenderer::GetForwardLightingView(const SceneRenderOptions& options)
	{
		return IsGlobalIlluminationOverlayView(options.LightingView) ? SceneLightingView::None : options.LightingView;
	}

	bool SceneRenderer::NeedsToolForms(const SceneRenderOptions& options) const
	{
		return GetForwardLightingView(options) != SceneLightingView::None || options.ProbeCapture || !m_Specification.SpecularEnergyCompensation
			|| !m_Specification.HorizonFade || !m_Specification.HorizonCut;
	}

	uint32_t SceneRenderer::GetMaterialForms(const PipelineKey& key, const PipelineForms& forms)
	{
		const bool forward = key.PassType == Pass::Opaque || key.PassType == Pass::Transparent || key.PassType == Pass::Glass;
		if (forward && forms.WholeMaterialForms)
			return RenderData::c_MaterialFormBox | RenderData::c_MaterialFormRipples | RenderData::c_MaterialFormCoat | RenderData::c_MaterialFormTools;
		uint32_t read = 0;
		if (key.BoxProjected)
			read |= RenderData::c_MaterialFormBox;
		if (key.BoxProjected && (forward || (key.PassType == Pass::Prepass && key.Surface)))
			read |= RenderData::c_MaterialFormRipples;
		if (key.BoxProjected && forward)
			read |= RenderData::c_MaterialFormCoat;
		if (forward)
			read |= RenderData::c_MaterialFormTools;
		return forms.MaterialForms & read;
	}

	bool SceneRenderer::GoesOnWithMaterialForms(const RenderScene& renderScene) const
	{
		// Into Play and back: a clone after its source, and the source after its clone.
		return m_MaterialFormsSceneId != 0 && (m_MaterialFormsSceneId == renderScene.GetId() || m_MaterialFormsSceneId == renderScene.GetCloneSource()
			|| m_MaterialFormsCloneSource == renderScene.GetId());
	}

	bool SceneRenderer::WaitsForLightingView(Scene& scene, const SceneRenderOptions& options, const nvrhi::FramebufferInfo* target)
	{
		if (m_Specification.WaitForPipelines || !m_TargetsValid)
			return false;
		bool ready = true;
		if (GetForwardLightingView(options) != SceneLightingView::None && (m_MaterialForms & RenderData::c_MaterialFormTools) == 0
			&& GoesOnWithMaterialForms(RenderScene::Get(scene)))
			ready = PrepareMaterialForms(m_MaterialForms | RenderData::c_MaterialFormTools);
		// With a light of another level there the frame goes on with that one (RenderFrame).
		if (IsGlobalIlluminationView(options.LightingView) && !m_GI)
			ready = PreparePipelines(scene, options, target) && ready;
		return !ready;
	}

	void SceneRenderer::ChooseMaterialForms(const RenderScene& renderScene, const SceneRenderOptions& options)
	{
		if (m_Lent.Mirrored)
		{
			m_MaterialForms = m_Lent.MaterialForms;
			return;
		}
		const bool goesOn = GoesOnWithMaterialForms(renderScene);
		const uint32_t tools = NeedsToolForms(options) ? RenderData::c_MaterialFormTools : 0u;
		// What the last material of a kind took with it stays in the pipelines: the picture is the same, and all of them would be compiled
		// anew without it.
		const uint32_t materials = GetSceneMaterialForms(*m_SceneGPU) | (goesOn ? m_MaterialForms & ~RenderData::c_MaterialFormTools : 0u);
		m_MaterialFormsSceneId = renderScene.GetId();
		m_MaterialFormsCloneSource = renderScene.GetCloneSource();
		if (!goesOn || m_Specification.WaitForPipelines || PrepareMaterialForms(materials | tools))
			m_MaterialForms = materials | tools;
		else
			m_MaterialForms |= tools; // A lighting view's are there by now (WaitsForLightingView)
		m_Stats.MaterialFormsPending = (materials & ~m_MaterialForms) != 0;
	}

	bool SceneRenderer::PrepareMaterialForms(uint32_t materialForms)
	{
		return materialForms == m_MaterialForms || PrepareRunningPipelines(materialForms, GetGlobalIlluminationLayout());
	}

	std::vector<SceneRenderer::PipelineKey> SceneRenderer::GetFieldForms(const PipelineKey& key, const GlobalIlluminationLayout* light)
	{
		std::vector<PipelineKey> forms { key };
		if (!light || (key.PassType != Pass::Opaque && key.PassType != Pass::Transparent && key.PassType != Pass::Glass))
			return forms;
		PipelineKey lit = key;
		lit.Field = true;
		lit.NearProbes = false;
		forms.push_back(lit);
		if (!light->NearProbes.Cascades.empty())
		{
			lit.NearProbes = true;
			forms.push_back(lit);
		}
		return forms;
	}

	bool SceneRenderer::PrepareRunningPipelines(uint32_t materialForms, const GlobalIlluminationLayout* light)
	{
		const PipelineForms wanted { .MaterialForms = materialForms, .WholeMaterialForms = m_Specification.WholeMaterialForms };
		bool ready = true;
		for (const auto& [key, pipeline] : m_ScenePipelines)
		{
			if (key.PassType == Pass::SelectionMask || key.PassType == Pass::Wireframe)
				continue; // The editor's alone, and small
			// A state that only plain draws had may be the first specialized one's.
			for (const bool specialized : { false, true })
			{
				if (specialized && (!ReadsMaterials(key.PassType) || (materialForms & ~RenderData::c_MaterialFormTools) == 0))
					continue; // Without a material of such a kind nothing draws with it
				for (PipelineKey changed : GetFieldForms(key, light))
				{
					changed.BoxProjected = specialized;
					changed.MaterialForms = GetMaterialForms(changed, wanted);
					ready = PrepareScenePipeline(changed) && ready;
					if (!m_PlanarViews.empty() && IsMirroredPass(key.PassType))
						ready = PrepareMirroredPipeline(changed) && ready;
					if (m_PlanarSurfaceForms != SurfaceForms::None)
						ready = PrepareSurfaceTwin(changed, wanted) && ready;
				}
			}
		}
		return ready;
	}

	SceneRenderer::PipelineForms SceneRenderer::GetFramePipelineForms() const
	{
		return { m_AreaLightsFrame, m_NearFieldFrame, m_DecalsFrame, m_ClipPlane.has_value(), m_MaterialForms, m_Specification.WholeMaterialForms };
	}

	nvrhi::IGraphicsPipeline* SceneRenderer::GetScenePipeline(const PipelineKey& requested)
	{
		const PipelineKey key = CompletePipelineKey(requested, GetFramePipelineForms());
		for (const auto& [cachedKey, pipeline] : m_ScenePipelines)
		{
			if (cachedKey == key)
				return pipeline;
		}

		// A mirrored view needs its form of the pipeline next: compiled on a worker beside this one.
		if (!m_PlanarViews.empty() && IsMirroredPass(key.PassType))
			PrepareMirroredPipeline(key);
		// And a frame that begins or ceases to show a plane the prepass's other form.
		if (m_PlanarSurfaceForms != SurfaceForms::None)
			PrepareSurfaceTwin(key, GetFramePipelineForms());
		nvrhi::GraphicsPipelineHandle pipeline = Renderer::GetPipelines().GetGraphicsPipeline(DescribeScenePipeline(key),
			GetScenePassFramebuffer(key)->getFramebufferInfo());
		ST_CORE_VERIFY(pipeline, "SceneRenderer: failed to create a scene pipeline");
		m_ScenePipelines.emplace_back(key, pipeline);
		return pipeline;
	}

	nvrhi::GraphicsPipelineDesc SceneRenderer::DescribeScenePipeline(const PipelineKey& key)
	{
		const bool backFacePass = key.PassType == Pass::LocalShadowBack || key.PassType == Pass::LocalShadowBackMasked;
		const bool localShadowPass = key.PassType == Pass::LocalShadow || key.PassType == Pass::LocalShadowMasked || backFacePass;
		const bool shadowPass = key.PassType == Pass::Shadow || key.PassType == Pass::ShadowMasked || localShadowPass;
		nvrhi::GraphicsPipelineDesc desc;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		if (localShadowPass)
			desc.VS = key.Skinned ? m_SkinnedLocalShadowVertexShader : m_LocalShadowVertexShader;
		else if (key.Skinned)
			desc.VS = shadowPass ? m_SkinnedShadowVertexShader : (key.Velocity ? m_SkinnedMeshVelocityVertexShader : m_SkinnedMeshVertexShader);
		else
			desc.VS = shadowPass ? m_ShadowVertexShader : (key.Velocity ? m_MeshVelocityVertexShader : m_MeshVertexShader);
		if (key.Clipped)
			desc.VS = GetClippedVertexShader(key.Skinned, key.Velocity);
		// The layout follows the vertex shader (the shader library names each shader by its entry), so that no pass
		// can give a shader attributes it does not read.
		const std::optional<SceneVertexLayout> vertexLayout = FindSceneVertexLayout(desc.VS->getDesc().debugName);
		ST_CORE_VERIFY(vertexLayout.has_value(), "SceneRenderer: vertex shader '{}' has no entry in c_SceneVertexEntries",
			desc.VS->getDesc().debugName);
		desc.inputLayout = m_SceneInputLayouts[static_cast<size_t>(*vertexLayout)];
		// The forward passes' form: with the rect lights' shading (PipelineKey::AreaLights), global illumination's field
		// (PipelineKey::Field), both or neither; the field's with the near probes (PipelineKey::NearProbes) or without.
		struct ForwardForms
		{
			const nvrhi::ShaderHandle& Plain;
			const nvrhi::ShaderHandle& Field;
			const nvrhi::ShaderHandle& FieldNear;
			const nvrhi::ShaderHandle& Area;
			const nvrhi::ShaderHandle& AreaField;
			const nvrhi::ShaderHandle& AreaFieldNear;
		};
		const auto forwardShader = [&key](const ForwardForms& forms) -> nvrhi::IShader*
		{
			if (key.AreaLights)
				return key.Field ? (key.NearProbes ? forms.AreaFieldNear.Get() : forms.AreaField.Get()) : forms.Area.Get();
			return key.Field ? (key.NearProbes ? forms.FieldNear.Get() : forms.Field.Get()) : forms.Plain.Get();
		};
		switch (key.PassType)
		{
			case Pass::Prepass:
				if (key.Surface && !key.Velocity)
					desc.PS = m_PrepassSurfaceStillPixelShader;
				else if (key.Surface)
					desc.PS = key.AreaLights ? m_PrepassSurfaceAreaPixelShader : m_PrepassSurfacePixelShader;
				else
					desc.PS = key.Velocity ? m_PrepassVelocityPixelShader : m_PrepassPixelShader;
				break;
			case Pass::ShadowMasked:
			case Pass::LocalShadowMasked:
			case Pass::LocalShadowBackMasked: desc.PS = m_ShadowMaskPixelShader; break;
			case Pass::Shadow:
			case Pass::LocalShadow:
			case Pass::LocalShadowBack: desc.PS = nullptr; break; // Depth only
			case Pass::Transparent:
				desc.PS = forwardShader({ m_ForwardTransparentPixelShader, m_ForwardTransparentFieldPixelShader, m_ForwardTransparentFieldNearPixelShader,
					m_ForwardTransparentAreaPixelShader, m_ForwardTransparentAreaFieldPixelShader, m_ForwardTransparentAreaFieldNearPixelShader });
				break;
			case Pass::Glass:
				if (key.Velocity)
					desc.PS = forwardShader({ m_GlassVelocityPixelShader, m_GlassVelocityFieldPixelShader, m_GlassVelocityFieldNearPixelShader,
						m_GlassVelocityAreaPixelShader, m_GlassVelocityAreaFieldPixelShader, m_GlassVelocityAreaFieldNearPixelShader });
				else
					desc.PS = forwardShader({ m_GlassPixelShader, m_GlassFieldPixelShader, m_GlassFieldNearPixelShader, m_GlassAreaPixelShader,
						m_GlassAreaFieldPixelShader, m_GlassAreaFieldNearPixelShader });
				break;
			case Pass::Opaque:
				if (key.Decals)
					desc.PS = forwardShader({ m_ForwardDecalsPixelShader, m_ForwardFieldDecalsPixelShader, m_ForwardFieldNearDecalsPixelShader,
						m_ForwardAreaDecalsPixelShader, m_ForwardAreaFieldDecalsPixelShader, m_ForwardAreaFieldNearDecalsPixelShader });
				else
					desc.PS = forwardShader({ m_ForwardPixelShader, m_ForwardFieldPixelShader, m_ForwardFieldNearPixelShader, m_ForwardAreaPixelShader,
						m_ForwardAreaFieldPixelShader, m_ForwardAreaFieldNearPixelShader });
				break;
			case Pass::SelectionMask: desc.PS = m_SelectionMaskPixelShader; break;
			case Pass::Wireframe:    desc.PS = m_WireframePixelShader; break;
		}
		if (key.MaterialForms != 0)
			desc.PS = GetMaterialSpecialization(desc.PS, key.MaterialForms);
		desc.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout() };
		if (shadowPass)
			desc.bindingLayouts.push_back(m_ShadowPushLayout);
		if (key.PassType == Pass::Wireframe)
			desc.bindingLayouts.push_back(m_WireframePushLayout);
		// Front faces are counter-clockwise; a mirroring transform reverses the winding on screen. The back faces' passes cull the
		// front faces instead of reversing the winding, so a pixel shader's facing stays the triangle's own (GetMaterialUV's box
		// projection takes the face's side from it).
		desc.renderState.rasterState.setFrontCounterClockwise(!key.Mirrored);
		if (key.DoubleSided)
			desc.renderState.rasterState.setCullNone();
		else if (backFacePass)
			desc.renderState.rasterState.setCullFront();
		else
			desc.renderState.rasterState.setCullBack();

		// Reversed-Z: nearer surfaces have larger depth values.
		nvrhi::DepthStencilState& depth = desc.renderState.depthStencilState;
		depth.setDepthTestEnable(true);
		switch (key.PassType)
		{
			case Pass::Prepass:
				depth.setDepthWriteEnable(true).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				break;
			case Pass::Shadow:
			case Pass::ShadowMasked:
			case Pass::LocalShadow:
			case Pass::LocalShadowMasked:
				depth.setDepthWriteEnable(true).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				// Push stored depth away from the light against shadow acne. NVRHI enables the depth bias only with a
				// non-zero constant part, which also keeps the slope part working.
				desc.renderState.rasterState.setDepthBias(c_ShadowDepthBias).setSlopeScaleDepthBias(c_ShadowSlopeDepthBias);
				break;
			case Pass::LocalShadowBack:
			case Pass::LocalShadowBackMasked:
				// Where the back faces are, unbiased: the filter counts a path's point as inside a solid only before the back face,
				// so a bias toward the light thins the solids the paths at a box's foot cross, and one away from it thickens
				// them into the space beside. No acne follows: the filter never compares a receiver with the back faces alone.
				depth.setDepthWriteEnable(true).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				break;
			case Pass::Opaque:
				depth.setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::Equal);
				break;
			case Pass::Glass:
				// Not in the prepass (its depth would hide what lies behind from the scene-color copy): it writes its own, so the
				// blended surfaces behind it stay hidden and the TAA and the overlays see it. No blending: HDR alpha 1.
				depth.setDepthWriteEnable(true).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				break;
			case Pass::SelectionMask:
				// The selected surfaces where nothing is in front of them, drawn with the camera's own matrices against the
				// jittered depth: with its bias.
				depth.setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				SetJitteredDepthBias(desc.renderState.rasterState);
				break;
			case Pass::Wireframe:
			{
				// The triangles' edges where nothing is in front of them, blended over the image: drawn with the camera's own matrices
				// against the frame's (jittered, with TAA) depth with its bias, which also lifts the edges off their own surfaces.
				desc.renderState.rasterState.setFillWireframe();
				depth.setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				SetJitteredDepthBias(desc.renderState.rasterState);
				nvrhi::BlendState::RenderTarget blend;
				blend.setBlendEnable(true)
					.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
					.setDestBlend(nvrhi::BlendFactor::InvSrcAlpha)
					.setSrcBlendAlpha(nvrhi::BlendFactor::One)
					.setDestBlendAlpha(nvrhi::BlendFactor::InvSrcAlpha);
				desc.renderState.blendState.setRenderTarget(0, blend);
				break;
			}
			case Pass::Transparent:
			{
				depth.setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				// The HDR target's alpha becomes the transmittance through the blended surfaces, the product of their 1 - alpha
				// (1 where there are none: everything before writes 1), which the TAA reads as how much of a pixel has no motion
				// of its own.
				nvrhi::BlendState::RenderTarget blend;
				blend.setBlendEnable(true)
					.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
					.setDestBlend(nvrhi::BlendFactor::InvSrcAlpha)
					.setSrcBlendAlpha(nvrhi::BlendFactor::Zero)
					.setDestBlendAlpha(nvrhi::BlendFactor::InvSrcAlpha);
				desc.renderState.blendState.setRenderTarget(0, blend);
				break;
			}
		}

		return desc;
	}

	nvrhi::IFramebuffer* SceneRenderer::GetScenePassFramebuffer(const PipelineKey& key) const
	{
		switch (key.PassType)
		{
			case Pass::Prepass:
				if (key.Surface)
					return key.Velocity ? m_SurfacePrepassFramebuffer : m_SurfaceStillFramebuffer;
				return key.Velocity ? m_MotionPrepassFramebuffer : m_PrepassFramebuffer;
			case Pass::Shadow:
			case Pass::ShadowMasked:           return m_ShadowFramebuffers[0];
			case Pass::LocalShadow:
			case Pass::LocalShadowMasked:
			case Pass::LocalShadowBack:
			case Pass::LocalShadowBackMasked:  return m_LocalShadowFramebuffer;
			case Pass::Glass:                  return key.Velocity ? m_GlassMotionFramebuffer : m_GlassFramebuffer;
			case Pass::SelectionMask:          return m_SelectionMaskFramebuffer;
			case Pass::Wireframe:              return m_OverlayFramebuffer;
			case Pass::Opaque:
			case Pass::Transparent:            return m_ForwardFramebuffer;
		}
		return nullptr;
	}

	nvrhi::IGraphicsPipeline* SceneRenderer::GetFullscreenPipeline(std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>>& cache,
		nvrhi::IShader* pixelShader, nvrhi::IBindingLayout* layout, const nvrhi::FramebufferInfo& framebufferInfo)
	{
		return GetFullscreenPipeline(cache, pixelShader, nvrhi::BindingLayoutVector { layout }, framebufferInfo);
	}

	nvrhi::IGraphicsPipeline* SceneRenderer::GetFullscreenPipeline(std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>>& cache,
		nvrhi::IShader* pixelShader, const nvrhi::BindingLayoutVector& layouts, const nvrhi::FramebufferInfo& framebufferInfo)
	{
		for (const auto& [info, pipeline] : cache)
		{
			if (info == framebufferInfo)
				return pipeline;
		}

		nvrhi::GraphicsPipelineHandle pipeline = Renderer::GetPipelines().GetGraphicsPipeline(DescribeFullscreenPipeline(pixelShader, layouts), framebufferInfo);
		ST_CORE_VERIFY(pipeline, "SceneRenderer: failed to create a fullscreen pipeline");
		cache.emplace_back(framebufferInfo, pipeline);
		return pipeline;
	}

	nvrhi::GraphicsPipelineDesc SceneRenderer::DescribeFullscreenPipeline(nvrhi::IShader* pixelShader, const nvrhi::BindingLayoutVector& layouts) const
	{
		nvrhi::GraphicsPipelineDesc desc;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.VS = m_FullscreenVertexShader;
		desc.PS = pixelShader;
		desc.bindingLayouts = layouts;
		desc.renderState.rasterState.setCullNone();
		desc.renderState.depthStencilState.setDepthTestEnable(false).setDepthWriteEnable(false);
		return desc;
	}

	void SceneRenderer::CollectLights(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, bool preview, RenderData::FrameConstants& frame)
	{
		ST_PROFILE_STAGE("Render.Extract");
		entt::registry& registry = scene.GetRegistry();

		frame.DirectionalLightDirection = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
		frame.DirectionalLightColor = glm::vec4(0.0f);
		// Written here, after RenderFrame assigned the vector whole, so the frame shades with this frame's disk.
		frame.ReflectionParams.w = 0.0f;
		m_ShadowLight = {};
		m_SunColor = glm::vec3(1.0f);
		auto useDirectionalLight = [&](const DirectionalLightComponent& light, const glm::vec3& direction)
		{
			frame.DirectionalLightDirection = glm::vec4(direction, 1.0f);
			frame.DirectionalLightColor = glm::vec4(light.Color * light.Intensity, 1.0f);
			// Its highlight takes the disk's size, with or without shadows.
			frame.ReflectionParams.w = RenderData::GetSunLobeAlpha2(light.ShadowSoftness);
			m_SunColor = light.Color;
			m_ShadowLight.Enabled = light.CastShadows && light.Intensity > 0.0f;
			m_ShadowLight.Direction = direction;
			m_ShadowLight.Distance = light.ShadowDistance;
			m_ShadowLight.Softness = light.ShadowSoftness;
			m_ShadowLight.Bias = light.ShadowBias;
			m_ShadowLight.NormalBias = light.ShadowNormalBias;
			m_ShadowLight.CascadeBlend = std::isfinite(light.CascadeBlend) ? std::clamp(light.CascadeBlend, 0.0f, DirectionalLightComponent::c_MaxCascadeBlend) : 0.0f;
			m_ShadowLight.ContactLength = std::isfinite(light.ContactShadowLength)
				? std::clamp(light.ContactShadowLength, 0.0f, DirectionalLightComponent::c_MaxContactShadowLength) : 0.0f;
			m_ShadowLight.Distribution = std::isfinite(light.CascadeDistribution) ? std::clamp(light.CascadeDistribution, 0.0f, 1.0f) : 0.9f;
		};
		float brightest = -1.0f;
		for (auto [entity, light, world] : registry.view<DirectionalLightComponent, WorldTransformComponent>().each())
		{
			if (!world.ActiveInHierarchy || light.Intensity <= brightest)
				continue;
			// Lights shine along their entity's -Z axis.
			const glm::vec3 direction = glm::vec3(world.Matrix * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
			const float length = glm::length(direction);
			if (!(length > 1e-6f))
				continue;
			brightest = light.Intensity;
			useDirectionalLight(light, direction / length);
		}
		// The preview sun is a default directional light (with shadows), for a scene without a sun of its own (a scene with
		// none of any light has none; SceneRenderOptions::PreviewWhatIsMissing keeps a scene's own). The preview sky's disk
		// follows it, like any sun.
		if (preview && brightest < 0.0f)
			useDirectionalLight(DirectionalLightComponent(), -GetPreviewSunDirection());

		frame.AmbientColor = glm::vec4(0.03f, 0.03f, 0.04f, 0.0f);
		for (auto [entity, sky, world] : registry.view<SkyLightComponent, WorldTransformComponent>().each())
		{
			if (!world.ActiveInHierarchy)
				continue;
			frame.AmbientColor = glm::vec4(sky.AmbientColor * sky.Intensity, 0.0f);
			break;
		}

		// Exponential depth slices between the near and far distance; the first slice also holds everything closer, the
		// last everything further away.
		const glm::uvec3 grid = m_Specification.LightClusterGrid;
		const float sliceNear = std::max(camera.Near, 0.01f);
		const float sliceFar = std::isfinite(camera.Far) ? std::clamp(camera.Far, sliceNear * 2.0f, 1.0e6f) : 1.0e6f;
		const float scale = static_cast<float>(grid.z) / std::log(sliceFar / sliceNear);
		frame.ClusterGrid = glm::uvec4(grid, m_Specification.MaxLightsPerCluster);
		frame.ClusterDepth = glm::vec4(scale, -scale * std::log(sliceNear), std::min(camera.Near, 0.0f), c_ClusterDepthEnd);

		m_LightCandidates.clear();
		m_Lights.clear();
		m_LightShapes.clear();
		m_LightBounds.clear();
		m_LightRecordIndices.clear();
		const RenderLights& lights = renderScene.GetLights();
		// Both paths alike: whether the scene has a rect light anywhere, not only in view (the GPU-driven path culls on the
		// GPU), chooses the forward shaders that shade them. Drawn or not: the forms shade the rest of a pixel's light a little
		// differently (the driver compiles the shader differently), so a light that flickers to no intensity, or is turned off
		// and on, must not switch every pixel's shader with it; only adding or removing a rect light does.
		m_AreaLightsFrame = lights.GetTypeCount(RenderData::c_LightRect) > 0;
		m_Stats.AreaLightShading = m_AreaLightsFrame;
		m_GPULightsFrame = m_GPUDrivenFrame && m_LightCullPipeline && m_LightCompactPipeline;
		if (m_GPULightsFrame)
		{
			// The GPU culls every light record into the light buffer (RunGPULightCulling): all lights in view, uncapped.
			m_GPULightRecords = m_SceneGPU->GetLightCapacity();
			frame.LightCounts = glm::uvec4(lights.GetCount() > 0 && m_GPULightRecords > 0 ? 1u : 0u, 1u, 0u, 0u);
			return;
		}

		// Point, spot and rect lights: frustum culled by the bounding sphere of the region they reach, then ranked by
		// relevance (lights containing the camera first, then by the projected size of that sphere), whatever their type.
		const Frustum frustum = GetCullFrustum(camera);
		const std::span<const RenderData::LightRecord> records = lights.GetRecords();
		for (uint32_t index = 0; index < records.size(); index++)
		{
			const RenderData::LightRecord& record = records[index];
			if (record.SpotAngles.z == 0.0f)
				continue;
			LightCandidate candidate;
			candidate.Bounds = record.Bounds;
			if (!frustum.IsSphereVisible(glm::vec3(candidate.Bounds), candidate.Bounds.w))
			{
				m_Stats.CulledLights++;
				continue;
			}
			candidate.Data.PositionRange = record.PositionRange;
			candidate.Data.Color = record.Color;
			candidate.Data.DirectionType = record.DirectionType;
			candidate.Data.SpotAngles = glm::vec4(record.SpotAngles.x, record.SpotAngles.y, 0.0f, record.Source.x);
			// A rect light's face, as LightCompact.comp writes it (zero for point and spot lights).
			candidate.Shape.AxisX = record.AxisX;
			candidate.Shape.AxisY = record.AxisY;
			candidate.Shape.Parameters = glm::vec4(record.Source.y, 4.0f * record.AxisX.w * record.AxisY.w, 0.0f, 0.0f);
			const float distance = glm::length(glm::vec3(candidate.Bounds) - camera.Position);
			if (camera.Orthographic)
				candidate.Relevance = candidate.Bounds.w; // The projected size does not depend on the distance
			else if (distance <= candidate.Bounds.w)
				candidate.Relevance = std::numeric_limits<float>::max();
			else
				candidate.Relevance = candidate.Bounds.w / (distance - candidate.Bounds.w);
			candidate.Order = index;
			m_LightCandidates.push_back(candidate);
		}

		// The order also decides which lights a full cluster keeps.
		std::sort(m_LightCandidates.begin(), m_LightCandidates.end(), [](const LightCandidate& a, const LightCandidate& b)
		{
			return a.Relevance != b.Relevance ? a.Relevance > b.Relevance : a.Order < b.Order;
		});
		if (m_LightCandidates.size() > m_Specification.MaxLights)
		{
			m_Stats.DroppedLights = static_cast<uint32_t>(m_LightCandidates.size() - m_Specification.MaxLights);
			m_LightCandidates.resize(m_Specification.MaxLights);
			if (!m_WarnedLightOverflow)
			{
				ST_CORE_WARN("SceneRenderer '{}': more than {} point, spot and rect lights are visible; the least relevant ones are not rendered", m_Specification.DebugName,
					m_Specification.MaxLights);
				m_WarnedLightOverflow = true;
			}
		}

		// Uploaded camera-relative (the shaders' positions are), the subtraction in double so lights near a camera far from
		// the origin keep their precision; the clusters' bounds are in view space.
		const glm::mat3 viewRotation(camera.View);
		const glm::dvec3 cameraPosition(camera.Position);
		for (const LightCandidate& candidate : m_LightCandidates)
		{
			RenderData::LightData light = candidate.Data;
			light.PositionRange = glm::vec4(glm::vec3(glm::dvec3(glm::vec3(light.PositionRange)) - cameraPosition), light.PositionRange.w);
			m_Lights.push_back(light);
			m_LightShapes.push_back(candidate.Shape);
			if (static_cast<uint32_t>(light.DirectionType.w) >= RenderData::c_LightRect)
				m_Stats.AreaLights++;
			m_LightRecordIndices.push_back(candidate.Order);
			const glm::vec3 relativeCenter(glm::dvec3(glm::vec3(candidate.Bounds)) - cameraPosition);
			m_LightBounds.push_back(RenderData::LightBounds { glm::vec4(viewRotation * relativeCenter, candidate.Bounds.w) });
		}
		frame.LightCounts = glm::uvec4(static_cast<uint32_t>(m_Lights.size()), 0, 0, 0);
	}

	void SceneRenderer::DrawBatches(nvrhi::ICommandList* commandList, Pass pass, bool transparent)
	{
		const std::vector<SceneDrawBatch>& batches = transparent ? m_TransparentBatches : m_OpaqueBatches;
		if (batches.empty())
			return;

		nvrhi::GraphicsState state;
		state.framebuffer = pass == Pass::Prepass ? GetPrepassFramebuffer() : m_ForwardFramebuffer.Get();
		state.viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y)));
		state.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable() };
		uint32_t firstArgument = transparent ? static_cast<uint32_t>(m_OpaqueBatches.size()) : 0u;
		std::span<const SceneDrawBatch> drawn = batches;
		if (pass == Pass::Transparent && m_GlassBatchCount > 0)
		{
			// Glass first, unblended, into its own attachments (with its motion in a frame with motion vectors).
			nvrhi::GraphicsState glassState = state;
			glassState.framebuffer = GetGlassFramebuffer();
			const bool glassVelocity = m_MotionFrame;
			const bool glassField = m_FieldFrame;
			DrawBuckets(commandList, glassState, drawn.first(m_GlassBatchCount), firstArgument,
				[glassVelocity, glassField](const SceneDrawBatch& batch)
				{
					PipelineKey key { Pass::Glass, batch.DoubleSided, batch.Mirrored, batch.Skinned, glassVelocity, false, glassField };
					key.BoxProjected = batch.BoxProjected;
					return key;
				},
				nullptr, nullptr);
			firstArgument += m_GlassBatchCount;
			drawn = drawn.subspan(m_GlassBatchCount);
		}
		// Blended transparent surfaces have no EQUAL test to agree with and write no motion: the plain shaders.
		const bool velocity = m_MotionFrame && pass != Pass::Transparent;
		const bool surface = IsSurfaceFrame() && pass == Pass::Prepass;
		const bool field = m_FieldFrame && (pass == Pass::Opaque || pass == Pass::Transparent);
		DrawBuckets(commandList, state, drawn, firstArgument,
			[pass, velocity, surface, field](const SceneDrawBatch& batch)
			{
				PipelineKey key { pass, batch.DoubleSided, batch.Mirrored, batch.Skinned, velocity, surface, field };
				key.BoxProjected = batch.BoxProjected;
				return key;
			},
			nullptr, nullptr);
		if (pass == Pass::Prepass)
			return;
		for (const SceneDrawBatch& batch : batches)
		{
			const MeshLOD& lod = m_FrameMeshes[batch.MeshSlot]->GetSubmeshes()[batch.SubmeshIndex].LODs[batch.LOD];
			m_Stats.DrawCalls++;
			m_Stats.Triangles += static_cast<uint64_t>(lod.IndexCount / 3) * batch.InstanceCount;
		}
	}

	void SceneRenderer::BuildLightClusters(nvrhi::ICommandList* commandList)
	{
		const glm::uvec3 grid = m_Specification.LightClusterGrid;
		const uint32_t clusterCount = grid.x * grid.y * grid.z;
		nvrhi::ComputeState state;
		state.pipeline = m_ClusterPipeline;
		state.bindings = { m_ClusterBindingSet };
		commandList->setComputeState(state);
		commandList->dispatch((clusterCount + c_ClusterThreadGroupSize - 1) / c_ClusterThreadGroupSize, 1, 1);
	}

	bool SceneRenderer::ValidateTarget(nvrhi::IFramebuffer* target)
	{
		const nvrhi::FramebufferDesc& desc = target->getDesc();
		const nvrhi::FramebufferInfoEx& info = target->getFramebufferInfo();
		// The final passes write one color output: further attachments would be left undefined.
		if (desc.colorAttachments.size() != 1 || !desc.colorAttachments[0].texture)
		{
			m_Errors.Report(fmt::format("the target framebuffer has {} color attachments; exactly one is required", desc.colorAttachments.size()));
			return false;
		}
		const nvrhi::FormatInfo& format = nvrhi::getFormatInfo(info.colorFormats[0]);
		if (format.kind != nvrhi::FormatKind::Normalized || format.isSigned || format.isSRGB || info.sampleCount != 1)
		{
			m_Errors.Report(fmt::format("the target's color format {} is not supported (single-sampled, non-sRGB UNORM required)", format.name));
			return false;
		}
		if (info.width != m_ViewportSize.x || info.height != m_ViewportSize.y)
		{
			m_Errors.Report(fmt::format("the target is {}x{} but the viewport is {}x{}; the renderer does not rescale", info.width, info.height, m_ViewportSize.x,
				m_ViewportSize.y));
			return false;
		}
		return true;
	}

	bool SceneRenderer::Render(Scene& scene, const SceneCamera& camera, nvrhi::IFramebuffer* target, const SceneRenderOptions& options)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Submit"); // Extraction (Render.Extract) nests in it
		m_LODCriteria = GetLODCriteria();
		// A lighting view whose pipelines are still being compiled shows the lit picture until they are there.
		std::optional<SceneRenderOptions> lit;
		if (WaitsForLightingView(scene, options, target ? &target->getFramebufferInfo() : nullptr))
		{
			lit = options;
			lit->LightingView = SceneLightingView::None;
		}
		const bool rendered = RenderFrame(scene, camera, target, lit ? *lit : options);
		m_Stats.LightingViewPending = m_Stats.LightingViewPending || (rendered && lit);
		if (rendered)
		{
			m_RenderCount++;
			ReportTextureUse(camera);
		}
		// The references the frame resolved end with it, so a renderer that stops rendering (a capture renderer between
		// captures, a hidden view) keeps none of the meshes, materials and textures it drew resident (the environment
		// cache keeps the sky light's map) and no asset manager alive.
		ReleaseFrameAssets();
		m_SceneGPU = nullptr; // Its mirror may go before the next frame (RenderSceneGPUCache::BeginFrame)
		return rendered;
	}

	glm::vec2 SceneRenderer::GetJitterClip(const glm::vec2& jitter) const
	{
		return glm::vec2(2.0f * jitter.x / static_cast<float>(m_ViewportSize.x), -2.0f * jitter.y / static_cast<float>(m_ViewportSize.y));
	}

	glm::vec2 SceneRenderer::GetTemporalJitter(uint32_t phase)
	{
		// The radical inverses of the phase's index in bases 2 and 3; the index starts at 1, since 0 is the origin of both.
		const auto radicalInverse = [](uint32_t index, uint32_t base)
		{
			float result = 0.0f;
			float scale = 1.0f / static_cast<float>(base);
			for (; index > 0; index /= base)
			{
				result += static_cast<float>(index % base) * scale;
				scale /= static_cast<float>(base);
			}
			return result;
		};
		const uint32_t index = phase % c_TemporalJitterPhases + 1;
		return glm::vec2(radicalInverse(index, 2), radicalInverse(index, 3)) - 0.5f;
	}

	glm::vec3 SceneRenderer::GetViewDirection(const SceneCamera& camera)
	{
		const glm::vec3 forward = -glm::vec3(camera.View[0][2], camera.View[1][2], camera.View[2][2]);
		const float forwardLength = glm::length(forward);
		return forwardLength > 0.0f ? forward / forwardLength : glm::vec3(0.0f, 0.0f, -1.0f);
	}

	bool SceneRenderer::IsCameraCut(const SceneCamera& camera) const
	{
		return !m_HasPreviousCamera || TextureStreamingPolicy::IsCameraCut(m_PreviousCameraPosition, m_PreviousCameraForward, camera.Position, GetViewDirection(camera));
	}

	glm::mat4 SceneRenderer::GetRelativeView(const SceneCamera& camera)
	{
		return glm::mat4(glm::mat3(camera.View));
	}

	void SceneRenderer::ReportTextureUse(const SceneCamera& camera)
	{
		// A view that jumped since the previous frame: what it needs now goes first.
		const glm::vec3 direction = GetViewDirection(camera);
		const bool cut = m_HasPreviousCamera && TextureStreamingPolicy::IsCameraCut(m_PreviousCameraPosition, m_PreviousCameraForward, camera.Position, direction);
		m_HasPreviousCamera = true;
		m_PreviousCameraPosition = camera.Position;
		m_PreviousCameraForward = direction;

		const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
		TextureStreamer* streamer = manager ? TextureStreamer::Find(*manager) : nullptr;
		if (!streamer)
			return;
		TextureStreamingView view;
		view.ViewportHeight = static_cast<float>(m_ViewportSize.y);
		view.Streaming = m_Specification.TextureStreaming;
		view.CameraCut = cut;
		streamer->ReportView(view, m_VisibleTextures);
	}

	GPUTimerRecord& SceneRenderer::BeginGPURecord()
	{
		// A record per profiler frame slot: a frame of a slot the newest record does not belong to starts the next record.
		GPUTimerRecord& newest = m_GPURecords[m_GPURecordIndex];
		if (newest.Slot != 0 && Renderer::IsInitialized() && newest.Slot != Renderer::GetGPUProfiler().GetOpenSlot())
		{
			m_GPURecordIndex = (m_GPURecordIndex + 1) % c_GPURecordCount;
			m_GPURecords[m_GPURecordIndex].Clear();
		}
		return m_GPURecords[m_GPURecordIndex];
	}

	void SceneRenderer::ResolveGPUStats(bool wait)
	{
		if (!Renderer::IsInitialized())
			return;
		ResolveCullCounters(wait);
		ResolveLightingViewStats(wait);
		ResolveGlobalIlluminationCounters(wait);
		GPUProfiler& profiler = Renderer::GetGPUProfiler();
		if (!profiler.IsEnabled())
			return;
		profiler.Resolve(wait);
		// The newest record whose timestamps are all written; older ones are then of no use.
		for (uint32_t age = 0; age < c_GPURecordCount; age++)
		{
			GPUTimerRecord& record = m_GPURecords[(m_GPURecordIndex + c_GPURecordCount - age) % c_GPURecordCount];
			if (record.Slot != 0 && record.Slot == m_ResolvedGPURecord)
				return; // Known already, as everything older
			if (record.Slot == 0)
				continue;
			if (!profiler.ReadRecord(record, m_GPUStageScratch))
				continue;
			m_GPUStats.HasTimes = true;
			m_GPUStats.Frame = record.ProfilerFrame;
			m_GPUStats.StageMs = m_GPUStageScratch;
			m_GPUStats.BusyMs = 0.0f;
			for (const GPUStageTime& stage : m_GPUStats.StageMs)
				m_GPUStats.BusyMs += stage.Milliseconds;
			m_ResolvedGPURecord = record.Slot;
			for (uint32_t older = age + 1; older < c_GPURecordCount; older++)
				m_GPURecords[(m_GPURecordIndex + c_GPURecordCount - older) % c_GPURecordCount].Clear();
			return;
		}
	}

	void SceneRenderer::AddSkyboxPipeline(PipelineRequests& pipelines, bool atmosphere)
	{
		nvrhi::GraphicsPipelineDesc desc;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.VS = m_FullscreenVertexShader;
		desc.PS = atmosphere ? m_AtmosphereSkyboxPixelShader : m_SkyboxPixelShader;
		desc.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout() };
		desc.renderState.rasterState.setCullNone();
		// The fullscreen triangle lies at depth 0 (the far plane with reversed-Z): it covers only empty pixels.
		desc.renderState.depthStencilState.setDepthTestEnable(true).setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		pipelines.Add(desc, GetScenePassFormats({ .PassType = Pass::Opaque }), atmosphere ? m_AtmosphereSkyboxPipeline : m_SkyboxPipeline);
	}

	bool SceneRenderer::RenderFrame(Scene& scene, const SceneCamera& camera, nvrhi::IFramebuffer* target, const SceneRenderOptions& options)
	{
		ResolveGPUStats(false);
		ResolveShadowViewStats();
		m_Stats = {};
		if (m_ViewportSize.x == 0 || m_ViewportSize.y == 0)
			return false; // Nothing to show (e.g. a minimized window); not an error
		if (!m_TargetsValid)
		{
			m_Errors.Report("the render targets are unavailable (see the previous error)");
			return false;
		}
		if (target && !ValidateTarget(target))
			return false;
		if (target && options.HDROutput)
		{
			m_Errors.Report("a frame with HDROutput has no target: its result is the HDR texture");
			return false;
		}
		if (m_Specification.HDROutputOnly && !options.HDROutput)
		{
			m_Errors.Report("a renderer of HDR images alone (SceneRendererSpecification::HDROutputOnly) cannot finish a frame: ask for HDROutput");
			return false;
		}
		if (!SetClipPlane(camera, options.ClipPlane))
			return false;

		// The scene's render proxies follow what changed since the last frame (world transforms included), and their mesh
		// layouts what the asset manager loaded.
		const Ref<AssetManagerBase>& assets = AssetManager::GetActive();
		RenderScene& renderScene = RenderScene::Get(scene);
		{
			// Following the scene's changes is the first part of extraction, like the culling and gathering below.
			ST_PROFILE_STAGE("Render.Extract");
			// Another user of the render scene (a second renderer, the editor's debug views) may have synced it already: the
			// stat counts the updates since this renderer's previous frame. The first renderer of a frame chooses the effects'
			// lights the scene keeps under its cap (RenderLights::SetFocus).
			renderScene.SetLightFocus(glm::dvec3(camera.Position), Renderer::GetFrameNumber());
			renderScene.Sync(assets);
			const uint64_t totalUpdates = renderScene.GetStats().TotalUpdates;
			// A clone of the render scene the renderer saw counts on from the source's updates (it copied their count).
			const bool seenBefore = m_ProxyUpdatesScene == renderScene.GetId() || (m_ProxyUpdatesScene != 0 && m_ProxyUpdatesScene == renderScene.GetCloneSource());
			m_Stats.ProxyUpdates = static_cast<uint32_t>(totalUpdates - (seenBefore ? m_ProxyUpdatesSeen : 0));
			m_SceneGoesOn = seenBefore;
			m_ProxyUpdatesScene = renderScene.GetId();
			m_ProxyUpdatesSeen = totalUpdates;
			m_Assets.BeginFrame(assets);
			PrepareExtraction(renderScene);
			m_Stats.TransientLights = renderScene.GetLights().GetTransientCount();
			m_Stats.DroppedTransientLights = renderScene.GetLights().GetDroppedTransientCount();
		}

		// The GPU's copy of the render scene, shared with the scene's other renderers: what changed since its last update
		// uploads now, in a command list of its own, ahead of this frame's. Only proxies it holds are drawn, with the meshes and
		// materials its tables hold: what is loaded (the frame's requests publish nothing, so they are what the frame resolves).
		m_SceneGPU = &Renderer::GetRenderSceneGPUs().Get(renderScene);
		RenderSceneGPUUpdate sceneUpload;
		if (!m_SceneGPU->Update(renderScene, assets, m_Specification.NewInstanceBytesPerFrame, &sceneUpload) && !m_SceneGPU->HasBuffers())
		{
			m_Errors.Report("the scene's GPU buffers are unavailable (see the previous error)");
			m_Stats = {};
			return false;
		}
		m_Stats.InstanceBytesUploaded += sceneUpload.InstanceBytes;
		m_Stats.InstanceUploadRanges += sceneUpload.InstanceRanges;
		m_Stats.ProxyBytesUploaded = sceneUpload.ProxyBytes;
		m_Stats.VisibilityBytesUploaded = sceneUpload.VisibilityBytes;
		m_Stats.PaletteBytesUploaded = sceneUpload.PaletteBytes;
		m_Stats.MaterialBytesUploaded = sceneUpload.MaterialBytes;
		m_Stats.DeferredInstanceBytes = m_SceneGPU->GetDeferredBytes();
		m_Stats.DeferredProxies = m_SceneGPU->GetDeferredProxies();
		ChooseMaterialForms(renderScene, options);

		// Temporal anti-aliasing (below) blends along the motion vectors.
		// The players' quality rows apply to the copy every pass reads.
		PostProcessComponent postProcess = GetPostProcessSettings(scene);
		ApplyQualityOverrides(postProcess, m_Specification.Quality);
		// A lighting view changed since the previous frame resets the history and, around its value views, the exposure's
		// readbacks; those views' frames hold the pre-exposure.
		BeginLightingViewFrame(options.LightingView);
		ChoosePreExposure(postProcess, options, IsLightingValueView(options.LightingView));
		m_Stats.PreExposure = m_PreExposure;
		m_Stats.PreExposureSettled = m_PreExposureSettled;
		m_Stats.LightingViewPending = options.LightingView != SceneLightingView::None && !IsGlobalIlluminationOverlayView(options.LightingView) && !m_LightingViewStats;
		// What the automatic exposure metered (frames late) and the gray card its key compared with (this frame's light).
		if (postProcess.AutoExposure && m_PreExposureAutomatic && m_MeteredLog2Luminance)
		{
			m_Stats.ExposureLog2Luminance = m_MeteredLog2Luminance;
			m_Stats.ExposureKeyStops = m_MeteredKeyStops;
		}
		const FrameFeatures features = GetFrameFeatures(postProcess, options);
		const bool temporalWanted = features.TemporalAntiAliasing;
		const TemporalAntiAliasingSettings temporalSettings = GetTemporalAntiAliasingSettings(postProcess);

		// Screen-space reflections, as the quality scales what the scene asks for (RendererQualitySettings::Reflections): the
		// Spatial modes trace every frame from the previous frame's color copy, along the motion vectors they ask for.
		// The traced modes trace once every mesh in reach was met; until then, and on devices without ray queries, they are the spatial ones.
		m_TracedReflectionsWanted = features.TracedReflections;
		const bool traceReflections = m_TracedReflectionsWanted && m_RayTracingPrograms && PrepareTracedReflectionPipelines() && m_RayTracingScene
			&& m_RayTracingPause == 0 && IsRaySceneReady() && m_RayTracingScene->IsReadyFor(renderScene);
		const bool spatialReflectionsWanted = features.SpatialReflections && !traceReflections;

		// Motion: the history holds the renderer's previous frame when that frame copied it (its latest frame asked for motion
		// too) and drew this render scene or the one it is a clone of (the same slots).
		// Motion blur asks for motion vectors on every frame it is wanted, so the motion history goes on. Traced reflections read
		// none, but the screen-space ones before them do: with the same prepass, nothing is compiled when the rays take over.
		m_MotionFrame = options.MotionVectors || options.ShowMotionVectors || temporalWanted || spatialReflectionsWanted || traceReflections || features.MotionBlur || m_Lent.Motion;
		const bool motionHistory = m_MotionFrame && m_MotionRender != 0 && m_MotionRender == m_RenderCount
			&& (m_Lent.Motion ? m_Lent.MotionHistory : m_MotionSceneId == renderScene.GetId() || renderScene.GetCloneSource() == m_MotionSceneId);
		bool motionFailed = false;
		if (m_MotionFrame)
		{
			// Until this frame copies it, the history holds no frame a later one could compare with (a failed frame leaves it so).
			m_MotionRender = 0;
			if (!EnsureMotionResources(motionHistory))
			{
				m_MotionFrame = false;
				motionFailed = true;
			}
		}
		m_Stats.MotionHistory = m_MotionFrame && motionHistory;

		// Temporal anti-aliasing: the history goes on from the renderer's previous frame when that frame resolved it, in this
		// device frame or the one before, of this render scene or the one it is a clone of (entering Play keeps it), without a
		// camera cut or a reset asked for (a resize released it). Counted in frames, never in time, so slow frames keep it.
		// Without its resources (or the motion vectors') the frame is drawn with FXAA.
		const bool cameraCut = IsCameraCut(camera);
		const bool historyReset = m_ResetHistory; // The TAA's branch clears it; spatial reflections start again on it too
		m_TemporalFrame = temporalWanted && m_MotionFrame && EnsureTemporalResources();
		const bool temporalFailed = temporalWanted && !m_TemporalFrame;
		m_TemporalResolved = false;
		glm::vec2 jitterClip(0.0f);
		glm::vec2 previousJitterClip(0.0f);
		if (m_TemporalFrame)
		{
			const uint64_t deviceFrame = Renderer::GetFrameNumber();
			const bool continues = m_TemporalFrames > 0 && m_TemporalRender != 0 && m_TemporalRender == m_RenderCount && !cameraCut && !m_ResetHistory
				&& (m_TemporalSceneId == renderScene.GetId() || renderScene.GetCloneSource() == m_TemporalSceneId)
				&& (deviceFrame == m_TemporalDeviceFrame || deviceFrame == m_TemporalDeviceFrame + 1);
			if (continues)
			{
				// Kept within the counter in whole cycles of the jitter, so its phases go on in order.
				constexpr uint32_t c_FramesWrap = 1u << 30;
				m_TemporalFrames = m_TemporalFrames + 1 < c_FramesWrap ? m_TemporalFrames + 1 : m_TemporalFrames + 1 - c_FramesWrap / 2;
				previousJitterClip = m_TemporalJitterClip;
			}
			else
			{
				m_TemporalFrames = 1;
				m_HistoryResets++;
			}
			m_TemporalRender = 0; // Until this frame resolved it
			m_TemporalDeviceFrame = deviceFrame;
			m_TemporalSceneId = renderScene.GetId();
			m_ResetHistory = false;
			m_Stats.Jitter = GetTemporalJitter((m_TemporalFrames - 1) % c_TemporalJitterPhases);
			jitterClip = GetJitterClip(m_Stats.Jitter);
			m_TemporalJitterClip = jitterClip;
		}
		m_Stats.TemporalAntiAliasing = m_TemporalFrame;
		m_Stats.TemporalFrames = m_TemporalFrame ? m_TemporalFrames : 0u;
		m_Stats.HistoryResets = m_HistoryResets;
		// Screen-space reflections. Checkerboard fetches the previous frame's resolved image: with TAA, once its history holds
		// that frame. Spatial reads the picture the renderer's previous frame kept of this render scene (or the one it is a
		// clone of), without a camera cut or a reset since; every frame keeps its own for the next.
		bool reflectionsWanted = false;
		m_ReflectionCopyFrame = false;
		m_TracedReflectionFrame = false;
		if (traceReflections)
		{
			reflectionsWanted = true;
			m_TracedReflectionFrame = EnsureTracedReflectionResources();
			m_ReflectionFrame = m_TracedReflectionFrame;
			if (!m_TemporalFrame)
				m_ResetHistory = false;
		}
		else if (spatialReflectionsWanted)
		{
			reflectionsWanted = true;
			m_ReflectionCopyFrame = m_MotionFrame && EnsureSpatialReflectionResources() && EnsureReflectionColorSource();
			m_ReflectionFrame = m_ReflectionCopyFrame && m_ReflectionColorRender != 0 && m_ReflectionColorRender == m_RenderCount && !cameraCut
				&& !historyReset && (m_ReflectionColorSceneId == renderScene.GetId() || renderScene.GetCloneSource() == m_ReflectionColorSceneId);
			if (!m_TemporalFrame)
				m_ResetHistory = false;
		}
		else
		{
			reflectionsWanted = m_TemporalFrame && m_TemporalFrames > 1 && features.CheckerboardReflections;
			m_ReflectionFrame = reflectionsWanted && EnsureScreenReflectionResources();
		}
		m_Stats.ScreenSpaceReflections = m_ReflectionFrame && !m_TracedReflectionFrame;
		m_Stats.TracedReflections = m_TracedReflectionFrame;
		m_Stats.TracedReflectionsPending = m_TracedReflectionsWanted && !traceReflections && m_RayTracingPause == 0;
		m_Stats.ScreenSpaceReflectionsPending = m_ReflectionCopyFrame && !m_ReflectionFrame;

		// The scene's mirrors, drawn before this frame with the exposure it has, its jitter, and the sky and the field its
		// previous frame lit surfaces with.
		RenderPlanarReflections(scene, renderScene, camera, options, cameraCut);
		if (m_Lent.Temporal)
		{
			// A mirrored view of a frame temporal anti-aliasing resolves takes that frame's place in the sequence.
			m_Stats.Jitter = m_Lent.Jitter;
			jitterClip = GetJitterClip(m_Lent.Jitter);
		}

		// Global illumination (experimental) runs where the scene's Post Process asks for it at a quality row other than Off, and
		// for its views (at the row's layout; a view at Off shows what High gives); a frame that wants none releases it, so
		// nothing is kept.
		const bool giAsked = features.GlobalIllumination;
		const bool giWanted = giAsked || IsGlobalIlluminationView(options.LightingView);
		bool giFailed = false;
		bool giWaits = false; // For its pipelines
		m_GIFrame = false;
		m_GIFieldConstants = {};
		if (giWanted)
		{
			std::optional<GlobalIlluminationLayout> giLayout = MakeGlobalIlluminationLayout();
			// A view of a running program goes on as it is until every pipeline the light needs is there: its own passes, and what this
			// view and its mirrors draw with, in the forms of the scene's materials, those that are still being compiled too.
			if (!m_Specification.WaitForPipelines && giLayout && !HasGlobalIlluminationResources(*giLayout))
			{
				const bool passesReady = PreparePipelines(scene, options, target ? &target->getFramebufferInfo() : nullptr);
				// A scene that just came drew nothing yet: what it needs was prepared with it, and the pipelines of the one before say nothing.
				const bool drawsReady = !m_SceneGoesOn || PrepareRunningPipelines(m_MaterialForms, &*giLayout);
				if (!passesReady || !drawsReady || m_Stats.MaterialFormsPending)
				{
					giWaits = true;
					giLayout = m_GI ? std::optional<GlobalIlluminationLayout>(m_GI->Layout) : std::nullopt;
				}
			}
			m_GIFrame = giLayout && EnsureGlobalIlluminationResources(*giLayout);
			giFailed = !m_GIFrame && !giWaits;
		}
		else if (m_GI)
		{
			std::vector<nvrhi::ResourceHandle> released;
			ReleaseGlobalIllumination(released);
			Renderer::ReleaseDeferred(std::move(released));
		}

		// Scene shaders work camera-relative (Include/Scene.slang): the view's translation is left out of its matrices. The jitter
		// is only in the frame's copy of the projection: what the CPU culls, chooses levels of detail and fits the cascades with
		// is the camera's own, and so are the motion vectors' matrices.
		RenderData::FrameConstants frame = {};
		frame.View = GetRelativeView(camera);
		frame.Projection = camera.Projection;
		if (m_TemporalFrame || m_Lent.Temporal)
			frame.Projection = glm::translate(glm::mat4(1.0f), glm::vec3(jitterClip, 0.0f)) * camera.Projection;
		frame.ViewProjection = frame.Projection * frame.View;
		frame.InverseView = glm::inverse(frame.View);
		frame.InverseProjection = glm::inverse(frame.Projection);
		frame.InverseViewProjection = glm::inverse(frame.ViewProjection);
		frame.JitterParams = glm::vec4(jitterClip, previousJitterClip);
		// Built in double, from the same products, so a camera that did not move gives the same matrix twice (no motion).
		frame.UnjitteredViewProjection = glm::mat4(glm::dmat4(camera.Projection) * glm::dmat4(frame.View));
		if (m_Lent.Temporal)
		{
			// Nothing resolves a mirrored view's picture before it is sampled with its offset taken out: what other frames draw after
			// their resolve, at the pixels of no jitter, lands in this one with everything else.
			frame.JitterParams = glm::vec4(0.0f);
			frame.UnjitteredViewProjection = frame.ViewProjection;
		}
		frame.PreviousViewProjection = frame.UnjitteredViewProjection;
		if (m_Stats.MotionHistory)
		{
			const glm::dvec3 offset = glm::dvec3(camera.Position) - glm::dvec3(m_MotionCamera.Position);
			frame.PreviousViewProjection = glm::mat4(glm::dmat4(m_MotionCamera.Projection) * glm::dmat4(m_MotionCamera.RelativeView)
				* glm::translate(glm::dmat4(1.0), offset));
			// A mirrored view's motion vectors leave its offset out: both ends of them have this frame's.
			if (m_Lent.Temporal)
				frame.PreviousViewProjection = glm::translate(glm::mat4(1.0f), glm::vec3(jitterClip, 0.0f)) * frame.PreviousViewProjection;
		}
		frame.TemporalParams = glm::vec4(m_Stats.MotionHistory ? 1.0f : 0.0f, m_PreExposure, 0.0f, m_ReflectionFrame && m_TemporalFrame ? 1.0f : 0.0f);
		frame.ReflectionParams = glm::vec4(m_PlanarFrame ? 2.0f : m_ReflectionFrame ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
		frame.CameraPosition = glm::vec4(camera.Position, camera.Near);
		const glm::vec3 forward = -glm::vec3(frame.InverseView[2]);
		frame.CameraForward = glm::vec4(glm::length(forward) > 1e-6f ? glm::normalize(forward) : glm::vec3(0.0f, 0.0f, -1.0f), camera.Orthographic ? 1.0f : 0.0f);
		// The TAA's disocclusion rejection compares a surface's distance along the previous camera's forward axis with the one the
		// history stored: that axis, how much farther along it this camera stands (in double: worlds are large), and the scale of
		// its margin (the near distance, or an orthographic view's height: positive for every camera).
		glm::vec4 temporalPreviousForward(glm::vec3(frame.CameraForward), camera.Orthographic ? camera.VerticalFOV : std::max(camera.Near, 0.001f));
		float temporalPreviousDepthOffset = 0.0f;
		if (m_Stats.MotionHistory)
		{
			const glm::dvec3 previousForward = -glm::dvec3(glm::inverse(glm::dmat4(m_MotionCamera.RelativeView))[2]);
			if (glm::length(previousForward) > 1e-6)
			{
				const glm::dvec3 axis = glm::normalize(previousForward);
				temporalPreviousForward = glm::vec4(glm::vec3(axis), temporalPreviousForward.w);
				temporalPreviousDepthOffset = static_cast<float>(glm::dot(glm::dvec3(camera.Position) - glm::dvec3(m_MotionCamera.Position), axis));
			}
		}
		frame.ViewportSize = glm::vec4(glm::vec2(m_ViewportSize), 1.0f / glm::vec2(m_ViewportSize));
		frame.TimeParams = glm::vec4(static_cast<float>(scene.GetTime()), 0.0f, 0.0f, 0.0f);
		// Preview lighting only stands in for lighting the scene does not have at all.
		const bool preview = UsesPreviewLighting(scene, options);
		m_Stats.PreviewLighting = preview;
		// The GPU-driven path culls and builds the opaque and shadow draws on the GPU, and culls the point and spot lights; the
		// CPU still resolves the frame's assets and fits the cascades, and draws transparent surfaces.
		m_GPUDrivenFrame = IsGPUDriven();
		m_Stats.GPUDriven = m_GPUDrivenFrame;
		// A render scene without proxies gives the GPU nothing to cull or draw (scenes of empty entities, an editor's new scene).
		m_GPUCullFrame = m_GPUDrivenFrame && renderScene.GetProxyCapacity() > 0;
		m_Stats.GPUCulled = m_GPUCullFrame;
		// The culled view's list: the GPU's culling or the CPU's extraction record into it (frames without it record nothing).
		m_CulledViewFrame = options.ShowCulled && !options.HDROutput;
		// What the frame leaves out by the proxies' visibility bits (both paths, the text and the shadow caches' content):
		// exclusions no entity has are dropped, so a Scene view with nothing hidden filters nothing and costs what a game's
		// frame does.
		m_ProxyFilter = ProxyVisibilityFilter { options.ExcludeProxyBits & renderScene.GetVisibilityBitsInUse(), options.RequireProxyBits };
		m_CulledProxies.clear();
		CollectLights(scene, renderScene, camera, preview, frame);
		const auto extractionStart = std::chrono::steady_clock::now();
		// The CPU's culling works in world space (the spatial index holds world bounds).
		const Frustum frustum = GetCullFrustum(camera);
		// What the frame requests: the GPU's visibility feedback where it can tell (SceneRendererSpecification::
		// VisibilityFeedback), else the CPU's walk of the view.
		if (cameraCut)
		{
			m_CutRender = m_RenderCount + 1;
			m_ResetVisibility = true; // Occlusion culling starts without history
			m_LODFadeFrame++;         // And so do level-of-detail fades: a frame skipped draws every level at once
		}
		m_LODFadeFrame++;
		// The sun's cascades' layout, the frame's view's alone (stable cascades). Their squares move texel by texel with the
		// camera, which keeps the visibility feedback: on feedback frames every cascade gets the slots of every caster the
		// feedback saw, and the last cascade, which reaches the shadow distance, holds every caster of every receiver.
		LayOutShadowCascades(camera);
		m_FeedbackFrame = UsesFeedback(renderScene);
		m_Stats.FeedbackRequests = m_FeedbackFrame;
		if (m_FeedbackFrame)
		{
			ApplyFeedback(renderScene, camera, frustum);
		}
		else
		{
			CullView(renderScene, camera, frustum);
			m_MarksRender = m_RenderCount + 1;
		}
		CollectDecals(renderScene, camera, frustum);
		FindShadowCasters(renderScene, camera, frustum, frame, !m_FeedbackFrame);
		// The local shadow views' casters: the CPU's on frames that walk the view (both paths), else bounds for the GPU's culling.
		// Their fades step by the time since the previous frame, not by frames: a fade lasts as long at any frame rate.
		const float localShadowFadeStep = GetLocalShadowFadeStep(StepSeconds(m_LastLocalShadowFadeTime, options));
		const auto localShadowStart = std::chrono::steady_clock::now();
		FindLocalShadowCasters(renderScene, camera, frustum, localShadowFadeStep, !m_FeedbackFrame, !m_FeedbackFrame);
		m_Stats.LocalShadowFindMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - localShadowStart).count();
		// Rendered with a reported limitation: keep the error so it is not logged every frame.
		bool degraded = motionFailed || temporalFailed || giFailed || (reflectionsWanted && !m_ReflectionFrame && !m_ReflectionCopyFrame);
		if (!m_LocalShadowLights.empty() && !EnsureLocalShadowAtlas())
		{
			ResetLocalShadows(); // Reported; no light casts a local shadow this frame
			m_Stats.LocalShadowLights = 0;
			m_Stats.LocalShadowFading = 0;
			m_Stats.LocalShadowFadingIn = 0;
			m_Stats.LocalShadowTileSizes = {};
			m_Stats.LocalShadowSizeCounts = {};
			m_Stats.LocalShadowViewsDrawn = 0;
			m_Stats.LocalShadowViewsPending = 0;
			degraded = true;
		}
		// Opaque surfaces take the shadowed rect lights' shadows from masks drawn after the prepass, which read the atlas's depth
		// ranges and its back faces. These are made with the first rect light view, also while its shadow has not faded in yet
		// (no mask): the views drawn then need them as well. A frame whose masks, ranges or back faces cannot be made renders
		// the rect lights without their shadows (reported), and their views are drawn again once the ranges and back faces exist.
		AssignAreaShadowMasks(renderScene.GetLights(), camera);
		const bool areaViews = !m_AreaShadowMasks.empty() || HoldsAreaShadowViews();
		if (areaViews && (!EnsureLocalShadowRanges() || !EnsureLocalShadowBackAtlas() || (!m_AreaShadowMasks.empty() && !EnsureShadowMasks(static_cast<uint32_t>(m_AreaShadowMasks.size()), true))))
		{
			m_Errors.Report("failed to create the rect lights' shadow masks, depth ranges or back faces; rendering rect lights without shadows");
			for (LocalShadowLight& light : m_LocalShadowLights)
			{
				if (light.Type == RenderData::c_LightRect)
				{
					light.Strength = 0.0f;
					light.MaskLayer = 0;
				}
			}
			m_AreaShadowMasks.clear();
			m_Stats.AreaShadowMasks = 0;
			degraded = true;
		}
		// Soft point and spot shadows read the depth ranges too: without them the lights keep the fixed filter (BuildLocalShadowData),
		// and the ranges made later are built for every view holding content.
		if (!areaViews && HoldsSoftLocalShadowViews() && !EnsureLocalShadowRanges())
		{
			m_Errors.Report("failed to create the local shadows' depth ranges; point and spot lights' shadows keep the fixed filter");
			degraded = true;
		}
		// Opaque surfaces take soft point and spot shadows from masks too, in the layers after the rect lights'; without them
		// they keep the fixed filter (reported).
		const bool spreadLocalShadows = m_Specification.SpreadLightingUpdates && m_Specification.CacheLocalShadows;
		AssignSoftShadowMasks(renderScene.GetLights(), camera, spreadLocalShadows, localShadowFadeStep);
		if (!m_SoftShadowMasks.empty() && !EnsureShadowMasks(static_cast<uint32_t>(m_AreaShadowMasks.size() + m_SoftShadowMasks.size()), !m_AreaShadowMasks.empty()))
		{
			m_Errors.Report("failed to create the soft shadow masks; point and spot lights' opaque surfaces keep the fixed filter");
			for (LocalShadowLight& light : m_LocalShadowLights)
			{
				light.SoftShare = 0.0f;
				light.SoftMaskLayer = 0;
			}
			m_SoftShadowMasks.clear();
			m_Stats.LocalShadowSoftMasks = 0;
			degraded = true;
		}
		// The CPU's lights name their shadow slots (the GPU-driven path's light culling reads them from a table).
		if (!m_GPULightsFrame && !m_LocalShadowLights.empty())
		{
			// Through a table by light record, filled for the frame's shadowed lights and cleared after.
			if (m_LocalShadowRecordSlots.size() < renderScene.GetLights().GetCapacity())
				m_LocalShadowRecordSlots.resize(renderScene.GetLights().GetCapacity(), 0u);
			for (uint32_t slot = 0; slot < m_LocalShadowLights.size(); slot++)
			{
				if (m_LocalShadowLights[slot].Strength > 0.0f && m_LocalShadowLights[slot].Record < m_LocalShadowRecordSlots.size())
					m_LocalShadowRecordSlots[m_LocalShadowLights[slot].Record] = slot + 1;
			}
			for (size_t index = 0; index < m_Lights.size(); index++)
			{
				const uint32_t record = m_LightRecordIndices[index];
				if (record >= m_LocalShadowRecordSlots.size() || m_LocalShadowRecordSlots[record] == 0)
					continue;
				m_Lights[index].SpotAngles.z = static_cast<float>(m_LocalShadowRecordSlots[record]);
				// A rect light's mask layer plus one (its SpotAngles.w is 0 otherwise).
				const uint32_t maskLayer = m_LocalShadowLights[m_LocalShadowRecordSlots[record] - 1].MaskLayer;
				if (maskLayer > 0)
					m_Lights[index].SpotAngles.w = static_cast<float>(maskLayer);
			}
			for (const LocalShadowLight& light : m_LocalShadowLights)
			{
				if (light.Record < m_LocalShadowRecordSlots.size())
					m_LocalShadowRecordSlots[light.Record] = 0;
			}
		}
		ResolveAssets(renderScene);
		FinishDecals(renderScene, camera, frame);
		if (m_GIFrame)
			PrepareGlobalIllumination(renderScene, assets, camera, options);
		// After the materials' lookups (which a still frame replays): the probes' captures, and the conversions of the frame.
		if (!GatherReflectionProbes(scene, camera, options.ReflectionProbeCaptures))
			degraded = true;
		GatherDraws(renderScene, camera, !m_GPUDrivenFrame);
		// Glass reads a copy of the frame before its transparent surfaces; without one it would show black behind it.
		if (m_GlassBatchCount > 0 && !EnsureSceneColorResources())
			degraded = true;
		GatherShadowDraws(renderScene, camera, frame, !m_GPUDrivenFrame);
		GatherLocalShadowDraws(renderScene, !m_GPUDrivenFrame);
		BuildLocalShadowData(camera);
		// With the jitter the selection outline comes from a mask of the selected instances drawn without it.
		m_SelectionBatches.clear();
		if (m_TemporalFrame && m_EntityIDTexture && !options.SelectedEntities.empty())
			GatherSelectionDraws(renderScene, camera, scene, options.SelectedEntities);
		BuildDrawArguments();
		// Before the GPU's culling is prepared: the cascades' occlusion culling needs their pyramids, made with the map.
		if (frame.ShadowParams.w > 0.0f && !EnsureShadowMap())
		{
			m_Errors.Report("failed to create the shadow map; rendering without shadows");
			frame.ShadowParams.w = 0.0f;
			m_Stats.CascadeCount = 0;
			degraded = true;
		}
		frame.ShadowBias.w = static_cast<float>(m_ShadowMapNearLayers);
		// Opaque surfaces take the sun's shadow from the screen-space mask: without it, no surface does (transparent ones neither).
		if (frame.ShadowParams.w > 0.0f && !EnsureScreenShadowResources())
		{
			m_Errors.Report("failed to create the screen-space shadow targets; rendering without sun shadows");
			frame.ShadowParams.w = 0.0f;
			m_Stats.CascadeCount = 0;
			degraded = true;
		}
		if (m_GPUDrivenFrame)
			PrepareGPUCulling(renderScene, camera);
		ReportVisibleAnimators(scene);
		m_Stats.ExtractMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - extractionStart).count() - m_Stats.SortMs;
		frame.AOParams = glm::vec4(postProcess.AmbientOcclusion ? 1.0f : 0.0f, postProcess.AmbientOcclusionMultiBounce ? 1.0f : 0.0f, 0.0f, 0.0f);
		const SceneLightingView forwardView = GetForwardLightingView(options);
		frame.MaterialParams = glm::vec4(m_Specification.FadeTextureLevels ? 1.0f : 0.0f, static_cast<float>(forwardView),
			m_Specification.SpecularAntiAliasing ? 1.0f : 0.0f, options.ProbeCapture ? 1.0f : 0.0f);
		// What a capture turned off (Include/Scene.slang, ST_CAPTURE_*): 0 in every other renderer's frames.
		frame.CaptureSwitches = glm::uvec4((m_Specification.SpecularEnergyCompensation ? 0u : RenderData::c_CaptureNoSpecularEnergy)
			| (m_Specification.HorizonFade ? 0u : RenderData::c_CaptureNoHorizonFade)
			| (m_Specification.HorizonCut ? 0u : RenderData::c_CaptureNoHorizonCut)
			| (options.LightSources ? 0u : RenderData::c_CaptureNoLightFaces), 0u, 0u, 0u);
		frame.ClipPlane = m_ClipPlane.value_or(glm::vec4(0.0f));

		bool buffersRecreated = !m_SceneBindingSet || m_BoundShadowMaps != GetBoundShadowMaps()
			|| m_BoundShadowRanges != (m_ShadowRanges ? m_ShadowRanges.Get() : m_DummyShadowRanges.Get()) || m_BoundScreenShadows != GetBoundScreenShadows()
			|| m_BoundLocalShadowAtlas != (m_LocalShadowAtlas ? m_LocalShadowAtlas.Get() : m_DummyLocalShadowAtlas.Get())
			|| m_BoundLocalShadowRanges != (m_LocalShadowRanges ? m_LocalShadowRanges.Get() : m_DummyLocalShadowRanges.Get())
			|| m_BoundAreaShadowMasks != (m_AreaShadowMaskArray ? m_AreaShadowMaskArray.Get() : m_DummyAreaShadowMasks.Get())
			|| m_BoundLocalShadowBackAtlas != (m_LocalShadowBackAtlas ? m_LocalShadowBackAtlas.Get() : m_DummyLocalShadowAtlas.Get())
			|| m_BoundSceneGPUVersion != m_SceneGPU->GetBufferVersion()
			|| m_BoundPreviousInstances != GetBoundPreviousInstances() || m_BoundPreviousPalette != GetBoundPreviousPalette();
		bool drawListsRecreated = false;
		bool cullRecreated = false;
		const bool buffersReady = (!m_GPUDrivenFrame || EnsureCullBuffers(cullRecreated))
			&& EnsureBufferCapacity(m_DrawListBuffer, m_DrawInstancesBuild.size(), sizeof(uint32_t), "DrawList", drawListsRecreated)
			&& EnsureBufferCapacity(m_ShadowDrawListBuffer, m_ShadowDrawInstancesBuild.size(), sizeof(uint32_t), "ShadowDrawList", drawListsRecreated)
			&& EnsureBufferCapacity(m_LightBuffer, m_GPULightsFrame ? m_GPULightRecords : m_Lights.size(), sizeof(RenderData::LightData), "Lights", buffersRecreated,
				BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_LightShapeBuffer, m_GPULightsFrame ? m_GPULightRecords : m_LightShapes.size(), sizeof(RenderData::LightShape), "LightShapes",
				buffersRecreated, BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_LightBoundsBuffer, m_GPULightsFrame ? m_GPULightRecords : m_LightBounds.size(), sizeof(RenderData::LightBounds), "LightBounds",
				buffersRecreated, BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_LocalShadowBuffer, m_LocalShadowData.size(), sizeof(RenderData::LocalShadowData), "LocalShadows", buffersRecreated)
			&& EnsureBufferCapacity(m_MaterialViewBuffer, GetMaterialViewRows(), sizeof(glm::vec4), "MaterialViews", buffersRecreated)
			&& EnsureBufferCapacity(m_DecalBuffer, m_FrameDecals.size(), sizeof(RenderData::DecalData), "Decals", buffersRecreated)
			&& EnsureBufferCapacity(m_DecalBoundsBuffer, m_FrameDecalBounds.size(), sizeof(RenderData::DecalBounds), "DecalBounds", buffersRecreated)
			// Every cluster's list from the first frame with decals on; frames without decals read none.
			&& EnsureBufferCapacity(m_DecalClusterBuffer, m_DecalsFrame ? static_cast<size_t>(m_Specification.LightClusterGrid.x) * m_Specification.LightClusterGrid.y
				* m_Specification.LightClusterGrid.z * (RenderData::c_MaxDecalsPerCluster + 1) : 1, sizeof(uint32_t), "DecalClusters", buffersRecreated,
				BufferKind::StructuredUAV)
			&& EnsureBufferCapacity(m_DrawArgumentBuffer, m_DrawArgumentsBuild.size(), sizeof(nvrhi::DrawIndexedIndirectArguments), "DrawArguments", drawListsRecreated,
				BufferKind::IndirectArguments);
		buffersRecreated = buffersRecreated || drawListsRecreated || cullRecreated;
		if (cullRecreated)
		{
			// The culling tables start again in their new buffers, and the binding set names the new ones.
			m_CullBindingSet = nullptr;
			m_CullTablesUploaded = false;
		}
		if (!buffersReady)
		{
			// A replaced buffer holds nothing yet: upload everything to the next one.
			m_FullUpload = m_FullUpload || drawListsRecreated;
			m_Stats = {};
			return false;
		}
		// The soft masks' evaluation names the local shadows' buffer, which may have just been replaced: without its binding set
		// the masks are not drawn, and opaque surfaces keep the fixed filter (their data names no layer).
		if (!m_SoftShadowMasks.empty() && !EnsureSoftShadowMaskPipeline())
		{
			m_Errors.Report("failed to create the soft shadow masks' targets or binding sets; point and spot lights' opaque surfaces keep the fixed filter");
			for (RenderData::LocalShadowData& data : m_LocalShadowData)
				data.Penumbra.w = 0.0f;
			for (LocalShadowLight& light : m_LocalShadowLights)
				light.SoftMaskLayer = 0;
			m_SoftShadowMasks.clear();
			m_Stats.LocalShadowSoftMasks = 0;
		}

		m_Stats.Lights = static_cast<uint32_t>(m_Lights.size()) + (frame.DirectionalLightDirection.w > 0.0f ? 1u : 0u);
		// What the frame drew with: the quality, and the cascades' size after the limits and an allocation's fallback.
		m_Stats.Quality = m_Specification.Quality;
		m_Stats.ShadowMapSize = m_ShadowMapSize;

		nvrhi::ICommandList* commandList = m_CommandList;
		ReserveFrameConstantVersions();
		commandList->open();
		commandList->beginMarker(m_Specification.DebugName.c_str());
		// The GPU's time per pass: each stage runs from its first command to the next stage's.
		const RendererGPUStages& gpuStages = RendererGPUStages::Get();
		GPUPassTimer gpuTimer(commandList, gpuStages.Setup, &BeginGPURecord());
		if (m_Lent.Mirrored)
			gpuTimer.CountAs(gpuStages.PlanarReflections); // The view's own stages stay the view's
		if (m_GrownPreviousInstances || m_GrownPreviousPalette)
			RecordMotionGrowth(commandList);
		if (!UpdateEnvironment(scene, preview, frame, commandList))
			degraded = true; // The atmosphere's tables could not be made (reported); the scene has no environment
		if (options.ProbeCapture || !options.LightSources)
			frame.SunDiskDirection.w = 0.0f; // No disk in a probe's capture or a mirrored view (SceneRenderOptions)
		SetHeightFog(scene, camera, frame);
		if (!SetAerialPerspective(camera, frame))
			degraded = true; // Reported; the frame is drawn without the haze
		SetRooms(scene, camera, options.ProbeCapture || GetPathTracingScene(options), frame);
		// The texture table's changed entries (textures that streamed levels moved to other bindless slots) before anything
		// samples them; a table that grew has a new buffer, which the binding sets follow.
		TextureTable& textureTable = Renderer::GetTextureTable();
		const bool tableUploaded = textureTable.RecordUploads(commandList);
		const bool rebind = buffersRecreated || m_BoundEnvironmentCube != GetEnvironmentCube() || m_BoundIrradiance != GetIrradianceMap()
			|| m_BoundPrefiltered != GetPrefilteredMap() || m_BoundSkyView != GetBoundSkyView() || m_BoundAerialVolume != GetBoundAerialVolume()
			|| m_BoundReflectionProbes != GetBoundReflectionProbes() || m_BoundScreenReflections != GetBoundScreenReflections() || m_BoundSceneColor != GetBoundSceneColor()
			|| m_BoundGITextures != GetBoundGITextures()
			|| m_BoundTextureTableVersion != textureTable.GetBufferVersion();
		if (!tableUploaded || (rebind && !CreateSceneBindingSets()))
		{
			gpuTimer.End();
			commandList->endMarker();
			commandList->close();
			ExecuteFrame(commandList); // Keeps the environment processing that was recorded
			m_Errors.Report(tableUploaded ? "failed to create the scene binding sets" : "the texture table could not be uploaded (see the previous error)");
			m_FullUpload = m_FullUpload || drawListsRecreated;
			m_Stats = {};
			return false;
		}

		// The forward pass joins the field into the lit image (Include/IndirectLight.slang's GatherIndirectField) where the scene
		// asked for GI and the frame's field is used (ran, not pending): ReflectionParams.y 1 and .z the intensity, clamped to
		// [0, 4]. Otherwise the indirect light is Strata 0.7.0's, bit for bit (the views read the field without the join).
		if (m_GIFrame)
			SettleGlobalIllumination(frame);
		if (giWaits)
		{
			// Whatever the light of the level before says of itself.
			m_Stats.GlobalIlluminationWaitsForPipelines = true;
			m_Stats.GlobalIlluminationPending = true;
			m_Stats.GlobalIlluminationSettled = false;
		}
		if (giAsked && m_GIFrame && m_GIFieldConstants.FieldSize.w > 0.0f)
		{
			frame.ReflectionParams.y = 1.0f;
			frame.ReflectionParams.z = std::isfinite(postProcess.GlobalIlluminationIntensity)
				? std::clamp(postProcess.GlobalIlluminationIntensity, 0.0f, 4.0f) : 1.0f;
		}
		// A mirrored view joins the field of the view it belongs to.
		if (m_Lent.Field)
		{
			m_GIFieldConstants = MoveField(*m_Lent.Field, glm::dvec3(camera.Position));
			frame.ReflectionParams.y = 1.0f;
			frame.ReflectionParams.z = m_Lent.Field->Intensity;
		}
		m_FieldIntensity = frame.ReflectionParams.z;
		// Only such a frame, and one that shows a GI view (which samples the field wherever it shows), draws with the forward
		// shaders that hold the field's gather (PipelineKey::Field).
		m_FieldFrame = frame.ReflectionParams.y > 0.0f || forwardView == SceneLightingView::GlobalIllumination || forwardView == SceneLightingView::OpenShare;
		m_Stats.GlobalIlluminationShaded = m_FieldFrame;
		// The near probes are read where they ran this frame (GIFieldConstants::NearSize.w: Ultra's, and not pending).
		m_NearFieldFrame = m_FieldFrame && (m_GIFrame || m_Lent.Field) && m_GIFieldConstants.NearSize.w > 0.0f;
		m_Stats.GINearProbesShaded = m_NearFieldFrame;
		frame.TimeParams.y = static_cast<float>(m_SceneGPU->GetBoxWorldSlots().size());
		WriteFrameConstants(commandList, frame);
		// A scene that began anew, or stood long, has no waves worth following.
		constexpr double c_LongestStep = 0.25;
		const double sincePrevious = m_Stats.MotionHistory ? scene.GetTime() - m_MotionTime : 0.0;
		UploadMaterialViews(commandList, camera.Position, scene.GetTime(), sincePrevious > 0.0 && sincePrevious <= c_LongestStep ? sincePrevious : 0.0, buffersRecreated);
		commandList->writeBuffer(m_GIFieldConstantBuffer, &m_GIFieldConstants, sizeof(m_GIFieldConstants));
		UploadSceneData(commandList, drawListsRecreated);
		if (!m_LocalShadowData.empty())
			commandList->writeBuffer(m_LocalShadowBuffer, m_LocalShadowData.data(), m_LocalShadowData.size() * sizeof(RenderData::LocalShadowData));
		UploadReflectionProbes(commandList);
		if (frame.SkyParams.z > 0.0f)
			UploadRooms(commandList, frame);
		if (m_PlanarFrame)
			commandList->writeBuffer(m_PlanarSurfaceBuffer, &m_PlanarSurfaces, offsetof(RenderData::PlanarSurfaceBuffer, Planes) + m_PlanarSurfaces.Counts.x * sizeof(RenderData::PlanarSurfaceData));
		if (!m_Lights.empty())
		{
			commandList->writeBuffer(m_LightBuffer, m_Lights.data(), m_Lights.size() * sizeof(RenderData::LightData));
			commandList->writeBuffer(m_LightShapeBuffer, m_LightShapes.data(), m_LightShapes.size() * sizeof(RenderData::LightShape));
			commandList->writeBuffer(m_LightBoundsBuffer, m_LightBounds.data(), m_LightBounds.size() * sizeof(RenderData::LightBounds));
		}
		if (m_DecalsFrame)
		{
			commandList->writeBuffer(m_DecalBuffer, m_FrameDecals.data(), m_FrameDecals.size() * sizeof(RenderData::DecalData));
			commandList->writeBuffer(m_DecalBoundsBuffer, m_FrameDecalBounds.data(), m_FrameDecalBounds.size() * sizeof(RenderData::DecalBounds));
		}
		PrepareRayTracing(renderScene, camera, options, commandList, gpuTimer);
		if (m_RayTracingFrame)
			ReportTracedAnimators(scene);
		// The effect passes cull and upload with the frame's constants and binding sets (SceneEffect.h); a renderer without
		// passes, or whose passes have nothing to do, records nothing more.
		// Probe captures call none: effects are never baked into a probe.
		const bool effectPasses = !m_EffectPasses.empty() && !options.ProbeCapture && options.DrawEffects;
		const bool effectWork = effectPasses && PrepareEffectPasses(scene, camera, options, frame, commandList, gpuTimer);
		m_ReactiveFrame = false;

		if (m_GPUDrivenFrame)
		{
			// After the frame's uploads of what casters are drawn with: which cascades keep their layers (the culling draws
			// nothing into them).
			m_CachedCascadeMask = frame.ShadowParams.w > 0.0f ? PrepareShadowCache(renderScene, camera) : 0u;
			m_CullConstants.CachedCascades = m_CachedCascadeMask;
			m_Stats.CachedCascadeMask = m_CachedCascadeMask;
			SettleShadowOcclusion();
			if (!UploadCullTables(commandList))
			{
				gpuTimer.End();
				commandList->endMarker();
				commandList->close();
				ExecuteFrame(commandList); // Keeps the uploads that were recorded
				m_Errors.Report("the GPU's culling tables could not be uploaded (see the previous error)");
				m_Stats = {};
				return false;
			}
			gpuTimer.Next(gpuStages.Cull);
			commandList->beginMarker("Cull");
			RunGPUCulling(commandList, frame.ShadowParams.w > 0.0f || !m_LocalShadowViews.empty());
			commandList->endMarker();
		}

		if (m_GPULightsFrame && frame.LightCounts.x > 0)
		{
			commandList->beginMarker("LightCull");
			RunGPULightCulling(commandList, camera);
			commandList->endMarker();
		}
		if (frame.LightCounts.x > 0)
		{
			commandList->beginMarker("LightClusters");
			BuildLightClusters(commandList);
			commandList->endMarker();
		}
		if (m_DecalsFrame)
		{
			// Its own stage, which the next stage's start ends: the build overlaps the shadows that follow (their sets do not bind
			// its lists), so this times the dispatch, not the whole build.
			gpuTimer.Next(gpuStages.Decals);
			commandList->beginMarker("DecalClusters");
			BuildDecalClusters(commandList);
			commandList->endMarker();
		}
		// After the frame's constants and the atmosphere's tables; the next stage's start ends its interval.
		if (m_AerialFrame)
		{
			gpuTimer.Next(gpuStages.Aerial);
			commandList->beginMarker("Aerial");
			RenderAerialPerspective(commandList, camera);
			commandList->endMarker();
		}

		// New back faces hold nothing until views are drawn into them: the far plane, no back face (the filter's looks inside solids
		// then find none, as without them).
		if (m_LocalShadowBackAtlas && !m_LocalShadowBackAtlasCleared)
		{
			commandList->clearDepthStencilTexture(m_LocalShadowBackAtlas, nvrhi::AllSubresources, true, 0.0f, false, 0);
			m_LocalShadowBackAtlasCleared = true;
		}
		const bool localShadowWork = !m_LocalShadowViews.empty() || !m_LocalShadowClears.empty() || m_LocalShadowRangesFresh;
		if (frame.ShadowParams.w > 0.0f || localShadowWork)
		{
			gpuTimer.Next(gpuStages.Shadows);
			commandList->beginMarker("Shadows");
			if (frame.ShadowParams.w > 0.0f)
			{
				FitCascades(commandList);
				if (m_GPUDrivenFrame)
					DrawGPUShadows(commandList);
				else
				{
					m_ShadowCacheValid = 0; // The CPU path redraws every layer
					DrawShadows(commandList, static_cast<uint32_t>(frame.ShadowParams.w));
					BuildShadowRanges(commandList, (1u << m_CascadeCount) - 1u);
				}
			}
			if (localShadowWork)
			{
				commandList->beginMarker("LocalShadows");
				ClearUnneededLocalShadowTiles(commandList);
				if (m_GPUDrivenFrame)
					DrawGPULocalShadows(commandList);
				else
					DrawLocalShadows(commandList);
				BuildLocalShadowRanges(commandList);
				commandList->endMarker();
			}
			commandList->endMarker();
		}

		gpuTimer.Next(gpuStages.Prepass);
		const glm::vec4 clear = camera.ClearColor;
		commandList->clearDepthStencilTexture(m_DepthTexture, nvrhi::AllSubresources, true, 0.0f, false, 0);
		commandList->clearTextureFloat(m_NormalTexture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
		if (m_EntityIDTexture)
			commandList->clearTextureUInt(m_EntityIDTexture, nvrhi::AllSubresources, 0);
		// What memory held before would reach the picture where nothing is drawn: passes read their pixel's neighbors, past an
		// object's outline too (ReflectionGather.comp).
		if (IsSurfaceFrame())
			commandList->clearTextureFloat(m_SurfaceTexture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
		if (m_MotionFrame)
			commandList->clearTextureFloat(m_VelocityTexture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
		// The clear color is a luminance too: pre-exposed like everything drawn over it.
		commandList->clearTextureFloat(m_HDRTexture, nvrhi::AllSubresources,
			nvrhi::Color(SRGBToLinear(clear.r) * m_PreExposure, SRGBToLinear(clear.g) * m_PreExposure, SRGBToLinear(clear.b) * m_PreExposure, 1.0f));

		commandList->beginMarker("Prepass");
		if (m_GPUDrivenFrame)
		{
			DrawGPUView(commandList, Pass::Prepass, 0, m_CullConstants.FirstPhaseViewBuckets);
			if (IsOcclusionCulled())
			{
				// What the first phase did not draw, found visible against its depth, in the same frame.
				RunOcclusionPhase(commandList);
				DrawGPUView(commandList, Pass::Prepass, m_CullConstants.FirstPhaseViewBuckets, m_CullConstants.ViewBucketCount);
			}
			RecordCullReadback(commandList);
		}
		else
			DrawBatches(commandList, Pass::Prepass, false);
		commandList->endMarker();

		// The sun's, the shadowed rect lights' and the soft point and spot lights' shadows on every opaque pixel of the prepass,
		// before anything shades them.
		if (frame.ShadowParams.w > 0.0f || !m_AreaShadowMasks.empty() || !m_SoftShadowMasks.empty())
		{
			gpuTimer.Next(gpuStages.ScreenShadows);
			commandList->beginMarker("ScreenShadows");
			if (frame.ShadowParams.w > 0.0f)
			{
				RenderScreenShadows(commandList, frame);
				m_Stats.ScreenShadows = true;
			}
			// The soft lights' first: the rect lights' evaluation stays the last in the scratch target (GetAreaShadowEvaluation).
			if (!m_SoftShadowMasks.empty())
				RenderSoftShadowMasks(commandList);
			if (!m_AreaShadowMasks.empty())
				RenderAreaShadowMasks(commandList);
			commandList->endMarker();
		}

		if (postProcess.AmbientOcclusion)
		{
			gpuTimer.Next(gpuStages.AO);
			commandList->beginMarker("AmbientOcclusion");
			if (!RenderAmbientOcclusion(commandList, postProcess))
				degraded = true; // Reported; the occlusion reads the full depth
			commandList->endMarker();
		}
		if (m_GIFrame)
		{
			gpuTimer.Next(gpuStages.RadianceCascades);
			commandList->beginMarker("GlobalIllumination");
			if (!RecordGlobalIllumination(commandList))
			{
				// Reported once while it lasts (a degraded frame keeps the error); the voxels did not get the frame's work, so
				// it is neither settled nor done (the next frame starts the clipmap over).
				degraded = true;
				m_Stats.GlobalIlluminationPending = true;
				m_Stats.GlobalIlluminationSettled = false;
				// The forward pass reads no field this frame (a newer version of its constants, which the draws below bind; the
				// buffer's versions count this second write: c_MaxGIFieldConstantWrites).
				m_GIFieldConstants.FieldSize.w = 0.0f;
				commandList->writeBuffer(m_GIFieldConstantBuffer, &m_GIFieldConstants, sizeof(m_GIFieldConstants));
			}
			commandList->endMarker();
		}
		if (!m_ReflectionProbeConversions.empty() || m_ReflectionFrame || m_PlanarFrame)
		{
			gpuTimer.Next(gpuStages.Reflections);
			commandList->beginMarker("Reflections");
			ConvertReflectionProbes(commandList);
			if (m_TracedReflectionFrame)
				degraded = !TraceReflections(commandList, postProcess, frame.FogParams.x > 0.0f || frame.FogParams.z > 0.0f) || degraded;
			else if (m_ReflectionFrame && m_SpatialReflectionResources)
				TraceSpatialReflections(commandList, postProcess);
			else if (m_ReflectionFrame)
				TraceScreenReflections(commandList, postProcess);
			// The planes, then what was traced below them. Not before the traces: with their passes in front, the traces' resolve, whose groups share much
			// memory, took up to five times as long in some processes (3.1 ms for two planes at 3840x2160 instead of 1.5; RTX 5090, driver 621.01).
			if (m_PlanarFrame)
			{
				gpuTimer.Next(gpuStages.PlanarReflections);
				if (!ComposePlanarSurfaces(commandList))
				{
					m_Errors.Report("failed to create the planar reflections' binding set; their surfaces are not up to date");
					degraded = true;
				}
				if (m_ReflectionFrame && !MergeScreenReflections(commandList))
				{
					m_Errors.Report("failed to create the reflections' merge binding set; screen-space reflections do not show beside planar ones");
					degraded = true;
				}
			}
			commandList->endMarker();
		}
		// The effects' compute work, with the depth, the light clusters, the shadows and the GI field ready.
		if (effectWork)
		{
			commandList->beginMarker("Effects");
			const FrameStageID stage = gpuTimer.GetStage();
			for (size_t pass = 0; pass < m_EffectPasses.size(); pass++)
			{
				if (m_EffectPassesPrepared[pass])
					m_EffectPasses[pass]->RecordCompute(commandList);
			}
			gpuTimer.Next(stage);
			commandList->endMarker();
		}
		gpuTimer.Next(gpuStages.Opaque);
		commandList->beginMarker("Opaque");
		if (m_GPUDrivenFrame)
			DrawGPUView(commandList, Pass::Opaque, 0, m_CullConstants.ViewBucketCount);
		else
			DrawBatches(commandList, Pass::Opaque, false);
		commandList->endMarker();

		if (frame.EnvironmentParams.w > 0.0f && frame.SkyParams.y > 0.0f)
		{
			// The atmosphere's background comes from its sky-view table (the variant), the other skies' from the environment cube.
			const nvrhi::GraphicsPipelineHandle& skyboxPipeline = m_AtmosphereFrame ? m_AtmosphereSkyboxPipeline : m_SkyboxPipeline;
			if (!skyboxPipeline)
			{
				PipelineRequests pipelines;
				AddSkyboxPipeline(pipelines, m_AtmosphereFrame);
				const bool created = pipelines.Create(Renderer::GetPipelines());
				ST_CORE_VERIFY(created, "SceneRenderer: failed to create the skybox pipeline");
			}
			nvrhi::GraphicsState skyState;
			skyState.pipeline = skyboxPipeline;
			skyState.framebuffer = m_ForwardFramebuffer;
			skyState.viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y)));
			skyState.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable() };
			commandList->beginMarker("Sky");
			commandList->setGraphicsState(skyState);
			commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
			commandList->endMarker();
		}
		gpuTimer.Next(gpuStages.Transparent);
		const bool keepColorCopy = m_ReflectionCopyFrame && !m_TemporalFrame;
		if ((m_GlassBatchCount > 0 && m_SceneColorTexture) || keepColorCopy)
		{
			commandList->beginMarker("SceneColorCopy");
			CopySceneColor(commandList, m_SceneColorSets.front());
			if (keepColorCopy)
				KeepReflectionColor(commandList, renderScene.GetId());
			commandList->endMarker();
			m_Stats.SceneColorCopies = 1;
		}
		commandList->beginMarker("Transparent");
		DrawBatches(commandList, Pass::Transparent, true);
		commandList->endMarker();
		// Effects draw after the blended submeshes, into the HDR target with the depth read-only.
		m_HistogramRecorded = false;
		if (effectWork)
		{
			// Automatic exposure meters the frame as it is before its effects draw (UpdateExposure meters this histogram): the
			// scene around a fire keeps the exposure it has without it, as an eye adapts to the dark around a flame and not to
			// the flame, and a burst of sparks never pumps it; glass and other blended surfaces are metered as before. Lighting
			// views meter what they show, drawn later.
			if (postProcess.AutoExposure && !options.HDROutput && options.LightingView == SceneLightingView::None && m_ExposureBindingSet)
			{
				commandList->beginMarker("ExposureHistogram");
				RecordExposureHistogram(commandList, postProcess, m_ExposureBindingSet);
				commandList->endMarker();
				m_HistogramRecorded = true;
			}
			commandList->beginMarker("Effects");
			const FrameStageID stage = gpuTimer.GetStage();
			// The reactive mask starts empty in frames the TAA resolves (it reads it only in those).
			if (m_TemporalFrame)
			{
				commandList->clearTextureFloat(m_ReactiveTexture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
				m_ReactiveFrame = true;
			}
			for (size_t pass = 0; pass < m_EffectPasses.size(); pass++)
			{
				if (m_EffectPassesPrepared[pass])
					m_EffectPasses[pass]->DrawTranslucent(commandList, m_EffectFramebuffer);
			}
			gpuTimer.Next(stage);
			commandList->endMarker();
		}
		if (effectPasses)
		{
			for (const Scope<ISceneEffectPass>& pass : m_EffectPasses)
				pass->ContributeStats(m_Stats.Effects);
		}

		// After every pass that reads the history: it now holds this frame for the next.
		if (m_MotionFrame)
		{
			if (m_Lent.Motion)
			{
				m_MotionRender = m_RenderCount + 1; // The view keeps the instances; the camera is its own
			}
			else
			{
				gpuTimer.Next(gpuStages.TAA);
				commandList->beginMarker("MotionCopy");
				RecordMotionCopy(commandList, renderScene, !motionHistory);
				commandList->endMarker();
			}
			m_MotionCamera = MotionCamera { frame.View, camera.Projection, camera.Position };
			m_MotionTime = scene.GetTime();
			if (m_TemporalFrame)
			{
				commandList->beginMarker("TAA");
				ResolveTemporal(commandList, temporalSettings, temporalPreviousForward, temporalPreviousDepthOffset);
				commandList->endMarker();
				m_TemporalResolved = true;
				if (m_ReflectionCopyFrame)
				{
					gpuTimer.Next(gpuStages.Transparent); // Where the copy of a frame without temporal anti-aliasing counts
					commandList->beginMarker("SceneColorCopy");
					CopySceneColor(commandList, m_ReflectionLevelSets[m_HistoryIndex]);
					KeepReflectionColor(commandList, renderScene.GetId());
					commandList->endMarker();
					m_Stats.SceneColorCopies++;
				}
			}
		}
		const bool pathTraced = RenderPathTracing(commandList, renderScene, camera, options, frame, postProcess, gpuTimer);
		if (options.HDROutput)
		{
			// The HDR image is the result: what loads counts as for any frame, nothing is post-processed or composed.
			const AssetResolveStats& assetStats = m_Assets.GetStats();
			m_Stats.PendingAssets = assetStats.Pending + m_Stats.Effects.PendingAssets + m_PlanarPendingAssets;
			m_Stats.RequestsByVisibility = assetStats.Requested;
			m_Stats.PrefetchRequests = assetStats.Prefetched;
			m_Stats.GetAssetCalls = assetStats.GetAssetCalls;
			gpuTimer.End();
			commandList->endMarker();
			commandList->close();
			ExecuteFrame(commandList);
			if (m_GPUDrivenFrame)
				SubmitCullReadback();
			CommitShadowCache();
			CommitLocalShadows();
			if (m_TemporalResolved)
				m_TemporalRender = m_RenderCount + 1;
			m_Stats.Rendered = true;
			m_HasRenderedFrame = true;
			if (!degraded)
				m_Errors.Clear();
			return true;
		}
		// Post-processing reads the resolved image with temporal anti-aliasing (the history's newest texture), the depth of field's
		// output on frames seen through a lens (perspective views, unless the players turned it off), and the motion blur's on
		// frames that blur: not without a motion history (the first frame, a resize, another render scene) or on a camera cut,
		// whose motion spans the cut.
		// The path-traced picture is in the HDR image, its edges smoothed by its own samples: nothing resolves or sharpens it.
		const bool resolved = m_TemporalResolved && !pathTraced;
		if (pathTraced)
			postProcess.AntiAliasing = false;
		PostSource postSource = resolved ? PostSource::History : PostSource::HDR;
		if (options.Lens && !camera.Orthographic && m_Specification.Quality.DepthOfField != SceneEffectChoice::Off)
		{
			gpuTimer.Next(gpuStages.DepthOfField);
			commandList->beginMarker("DepthOfField");
			if (RenderDepthOfField(commandList, *options.Lens, postSource))
				postSource = PostSource::DepthOfField;
			else
				degraded = true;
			commandList->endMarker();
		}
		if (features.MotionBlur && m_Stats.MotionHistory && !cameraCut)
		{
			gpuTimer.Next(gpuStages.MotionBlur);
			commandList->beginMarker("MotionBlur");
			if (RenderMotionBlur(commandList, postProcess, postSource))
				postSource = PostSource::MotionBlur;
			else
				degraded = true;
			commandList->endMarker();
		}
		gpuTimer.Next(gpuStages.Post);
		// The exposure key's reference: the luminance of a gray card (albedo 0.18) facing the directional light, as Forward.frag
		// lights it (the atmosphere's transmittance included); none without a light.
		std::optional<float> keyReferenceLog2;
		const float sunLuminance = glm::dot(glm::vec3(frame.DirectionalLightColor), glm::vec3(0.2126f, 0.7152f, 0.0722f)) * 0.18f / glm::pi<float>();
		if (frame.DirectionalLightDirection.w > 0.0f && sunLuminance > 0.0f && std::isfinite(sunLuminance))
			keyReferenceLog2 = std::log2(sunLuminance);
		if (postProcess.AutoExposure)
			m_Stats.ExposureKeyReferenceLog2 = keyReferenceLog2;
		// Where the directional light's disk is on screen (unjittered), for the lens flare's starburst: in front of a perspective
		// camera only (an orthographic one sees directions at infinity edge-on).
		std::optional<glm::vec2> sunUV;
		if (postProcess.LensFlare > 0.0f && frame.DirectionalLightDirection.w > 0.0f)
		{
			const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(-glm::vec3(frame.DirectionalLightDirection), 0.0f);
			if (clip.w > 1e-6f && std::isfinite(clip.x) && std::isfinite(clip.y))
			{
				const glm::vec2 ndc = glm::vec2(clip) / clip.w;
				sunUV = glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
			}
		}
		const bool bloom = RenderPostHDR(commandList, postProcess, options, postSource, keyReferenceLog2, sunUV, degraded);

		TextRenderStats textStats;
		m_FontAtlases->BeginFrame(TextRenderer::c_FrameRasterBudget);
		const bool text = m_TextRenderer->Prepare(scene, m_ViewportSize, options.DrawScreenSpaceText, camera.Position, commandList, textStats, options.ScreenView,
			m_ProxyFilter, &renderScene);
		m_Stats.Texts = textStats.Texts;
		m_Stats.ScreenSpaceTexts = textStats.ScreenSpaceTexts;
		m_Stats.HiddenScreenSpaceTexts = textStats.HiddenScreenSpaceTexts;
		m_Stats.ExcludedTexts = textStats.ExcludedTexts;
		m_Stats.TextGlyphs = textStats.Glyphs;
		m_Stats.PendingTextGlyphs = textStats.PendingGlyphs;
		m_Stats.RasterizedTextGlyphs = textStats.RasterizedGlyphs;
		const bool overlayPasses = PrepareOverlayPasses(scene, camera, options, commandList, gpuTimer);
		// Requested before the statistics count what is pending: a color lookup that loads leaves the frame incomplete.
		nvrhi::ITexture* colorLookup = ResolveColorLookup(postProcess);
		const AssetResolveStats& assetStats = m_Assets.GetStats();
		m_Stats.PendingAssets = assetStats.Pending + textStats.PendingFonts + m_Stats.Overlays.PendingAssets + m_Stats.Effects.PendingAssets
			+ m_PlanarPendingAssets;
		m_Stats.RequestsByVisibility = assetStats.Requested;
		m_Stats.PrefetchRequests = assetStats.Prefetched;
		m_Stats.GetAssetCalls = assetStats.GetAssetCalls;

		// Overlays (and text) are composed in the output texture, which is then copied into the target. Without a target or
		// anything to compose, the frame needs no output texture: renderers that only render into targets (games without
		// text) never allocate one.
		const bool overlays = HasOverlays(options) || text || overlayPasses;
		if ((!target || overlays) && !EnsureOutputTarget())
		{
			gpuTimer.End();
			commandList->endMarker();
			commandList->close();
			ExecuteFrame(commandList); // Keeps the uploads that were recorded
			if (m_GPUDrivenFrame)
				SubmitCullReadback();
			SubmitExposureReadback();
			SubmitShadowViewReadback();
			m_Stats = {};
			return false;
		}
		nvrhi::IFramebuffer* output = target && !overlays ? target : m_OutputFramebuffer.Get();
		if (!RenderPostDisplay(commandList, postProcess, temporalSettings, resolved, postSource, bloom, GetVignetteTangents(camera, m_ViewportSize),
				options.GrainSeed.value_or(static_cast<uint32_t>(m_RenderCount)), colorLookup, output, degraded))
		{
			// Nothing reached the output (the tone mapping's inputs could not be bound; reported): no image rather than a stale one.
			gpuTimer.End();
			commandList->endMarker();
			commandList->close();
			ExecuteFrame(commandList); // Keeps the uploads that were recorded
			if (m_GPUDrivenFrame)
				SubmitCullReadback();
			SubmitExposureReadback();
			m_Stats = {};
			return false;
		}

		if (overlays)
		{
			gpuTimer.Next(gpuStages.Overlays);
			if (m_TemporalFrame)
			{
				// The overlays keep the camera's own matrices, so their lines and glyphs stay steady (the frame's depth they test
				// against is the jittered one, JitterParams).
				RenderData::FrameConstants overlayFrame = frame;
				overlayFrame.Projection = camera.Projection;
				overlayFrame.ViewProjection = camera.Projection * frame.View;
				overlayFrame.InverseProjection = glm::inverse(camera.Projection);
				overlayFrame.InverseViewProjection = glm::inverse(overlayFrame.ViewProjection);
				WriteFrameConstants(commandList, overlayFrame);
			}
			if (IsGlobalIlluminationOverlayView(options.LightingView))
			{
				// First among the overlays: the voxels view replaces the image the others are drawn over; the probes view draws
				// over the lit image.
				const nvrhi::Viewport viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y));
				commandList->beginMarker(options.LightingView == SceneLightingView::Voxels ? "VoxelView" : "ProbeView");
				const bool drawn = m_GIFrame && (options.LightingView == SceneLightingView::Voxels ? DrawVoxelView(commandList, options, viewport)
					: DrawProbeView(commandList, viewport));
				if (!drawn)
					degraded = true; // Reported; the image is the lit one
				commandList->endMarker();
			}
			else if (options.LightingView != SceneLightingView::None)
			{
				// First among the overlays: the views of values replace the image the others are drawn over.
				commandList->beginMarker("LightingView");
				if (!RecordLightingView(commandList, options, frame, nvrhi::Viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y))))
					degraded = true; // Reported; the image is the lit one
				commandList->endMarker();
			}
			commandList->beginMarker("Overlays");
			const bool overlaysDrawn = RenderOverlays(commandList, scene, camera, options, text, overlayPasses);
			commandList->endMarker();
			if (!overlaysDrawn)
				degraded = true; // The image is complete without them; RenderOverlays reported why
			if (target)
			{
				commandList->beginMarker("Copy");
				DrawFullscreen(commandList, GetFullscreenPipeline(m_CopyPipelines, m_CopyPixelShader, m_CopyBindingLayout, target->getFramebufferInfo()), target,
					m_CopyBindingSet, nullptr, 0);
				commandList->endMarker();
			}
		}

		gpuTimer.End();
		commandList->endMarker();
		commandList->close();
		ExecuteFrame(commandList);
		if (m_GPUDrivenFrame)
			SubmitCullReadback();
		SubmitExposureReadback();
		SubmitShadowViewReadback();
		SubmitLightingViewReadback();
		SubmitGlobalIlluminationReadback();
		CommitShadowCache();
		CommitLocalShadows();

		if (m_TemporalResolved)
			m_TemporalRender = m_RenderCount + 1;
		m_Stats.Rendered = true;
		m_HasRenderedFrame = true;
		if (!degraded)
			m_Errors.Clear();
		return true;
	}

	void SceneRenderer::CreateOverlayResources()
	{
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		m_GridPixelShader = shaders.Get("Overlay/Grid.frag");
		m_OutlinePixelShader = shaders.Get("Overlay/Outline.frag");
		m_OutlineMaskPixelShader = shaders.Get("Overlay/OutlineMask.frag");
		m_StatusTintPixelShader = shaders.Get("Overlay/StatusTint.frag");
		m_DebugLineVertexShader = shaders.Get("Overlay/DebugLine.vert");
		m_DebugLinePixelShader = shaders.Get("Overlay/DebugLine.frag");
		m_CopyPixelShader = shaders.Get("PostProcess/Copy.frag");
		ST_CORE_VERIFY(m_GridPixelShader && m_OutlinePixelShader && m_OutlineMaskPixelShader && m_StatusTintPixelShader && m_DebugLineVertexShader && m_DebugLinePixelShader
			&& m_CopyPixelShader, "SceneRenderer overlay shaders are missing");

		// Slot 1: register b0 belongs to the frame constants.
		nvrhi::BindingLayoutDesc gridLayout;
		gridLayout.visibility = nvrhi::ShaderType::Pixel;
		gridLayout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::GridParameters)) };
		m_GridBindingLayout = Renderer::GetPipelines().GetBindingLayout(gridLayout);
		nvrhi::BindingSetDesc gridSet;
		gridSet.bindings = { nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer), nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::GridParameters)) };
		m_GridBindingSet = m_Device->createBindingSet(gridSet, m_GridBindingLayout);

		nvrhi::BindingLayoutDesc outlineLayout;
		outlineLayout.visibility = nvrhi::ShaderType::Pixel;
		outlineLayout.bindings = {
			nvrhi::BindingLayoutItem::Texture_SRV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
			nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::OutlineParameters))
		};
		m_OutlineBindingLayout = Renderer::GetPipelines().GetBindingLayout(outlineLayout);

		nvrhi::BindingLayoutDesc statusTintLayout;
		statusTintLayout.visibility = nvrhi::ShaderType::Pixel;
		statusTintLayout.bindings = {
			nvrhi::BindingLayoutItem::Texture_SRV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
			nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::StatusTintParameters))
		};
		m_StatusTintBindingLayout = Renderer::GetPipelines().GetBindingLayout(statusTintLayout);

		nvrhi::BindingLayoutDesc debugLineLayout;
		debugLineLayout.visibility = nvrhi::ShaderType::Vertex;
		debugLineLayout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0) };
		m_DebugLineBindingLayout = Renderer::GetPipelines().GetBindingLayout(debugLineLayout);
		nvrhi::BindingSetDesc debugLineSet;
		debugLineSet.bindings = { nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer) };
		m_DebugLineBindingSet = m_Device->createBindingSet(debugLineSet, m_DebugLineBindingLayout);
		const nvrhi::VertexAttributeDesc lineAttributes[] = {
			nvrhi::VertexAttributeDesc().setName("POSITION").setFormat(nvrhi::Format::RGB32_FLOAT).setBufferIndex(0)
				.setOffset(offsetof(DebugLineVertex, Position)).setElementStride(sizeof(DebugLineVertex)),
			nvrhi::VertexAttributeDesc().setName("COLOR").setFormat(nvrhi::Format::RGBA8_UNORM).setBufferIndex(0)
				.setOffset(offsetof(DebugLineVertex, Color)).setElementStride(sizeof(DebugLineVertex))
		};
		m_DebugLineInputLayout = Renderer::GetPipelines().GetInputLayout(lineAttributes, m_DebugLineVertexShader);

		bool recreated = false;
		const bool buffersCreated = EnsureBufferCapacity(m_SelectionBuffer, 64, sizeof(uint32_t), "Selection", recreated)
			&& EnsureBufferCapacity(m_TintBuffer, 64, sizeof(glm::uvec2), "EntityTints", recreated)
			&& EnsureBufferCapacity(m_DebugLineBuffer, 1024, sizeof(DebugLineVertex), "DebugLines", recreated, BufferKind::Vertex);
		ST_CORE_VERIFY(buffersCreated && m_GridBindingLayout && m_GridBindingSet && m_OutlineBindingLayout && m_StatusTintBindingLayout && m_DebugLineBindingLayout
			&& m_DebugLineBindingSet && m_DebugLineInputLayout, "SceneRenderer: failed to create overlay resources");
	}

	bool SceneRenderer::HasOverlays(const SceneRenderOptions& options)
	{
		return options.ShowGrid || !options.SelectedEntities.empty() || (options.DebugShapes && !options.DebugShapes->IsEmpty()) || !options.EntityTints.empty()
			|| options.ShowMotionVectors || options.ShowShadowView || options.LightingView != SceneLightingView::None || options.ShowWireframe
			|| options.ShowCulled;
	}

	bool SceneRenderer::DrawEntityTints(nvrhi::ICommandList* commandList, Scene& scene, std::span<const SceneEntityTint> tints, const nvrhi::Viewport& viewport)
	{
		// Sorted by id for the shader's binary search; the first color of an entity listed twice wins (a stable sort keeps
		// the given order among equal ids).
		m_TintEntries.clear();
		for (const SceneEntityTint& tint : tints)
		{
			if (tint.Target.GetScene() == &scene && tint.Target.IsValid())
				m_TintEntries.push_back(glm::uvec2(static_cast<uint32_t>(tint.Target.GetHandle()) + 1, DebugDraw::PackColor(tint.Color)));
		}
		// A few tints (the hover's, a placement's) on almost every editing frame: an insertion sort, stable and without the
		// buffer std::stable_sort allocates on some standard libraries; many (a debug view's) take the library's.
		constexpr size_t c_InsertionSortTints = 32;
		const auto byId = [](const glm::uvec2& a, const glm::uvec2& b) { return a.x < b.x; };
		if (m_TintEntries.size() <= c_InsertionSortTints)
		{
			for (size_t index = 1; index < m_TintEntries.size(); index++)
			{
				const glm::uvec2 entry = m_TintEntries[index];
				size_t at = index;
				for (; at > 0 && byId(entry, m_TintEntries[at - 1]); at--)
					m_TintEntries[at] = m_TintEntries[at - 1];
				m_TintEntries[at] = entry;
			}
		}
		else
		{
			std::stable_sort(m_TintEntries.begin(), m_TintEntries.end(), byId);
		}
		m_TintEntries.erase(std::unique(m_TintEntries.begin(), m_TintEntries.end(), [](const glm::uvec2& a, const glm::uvec2& b) { return a.x == b.x; }),
			m_TintEntries.end());
		if (m_TintEntries.empty())
			return true;

		bool recreated = false;
		if (!EnsureBufferCapacity(m_TintBuffer, m_TintEntries.size(), sizeof(glm::uvec2), "EntityTints", recreated))
			return false;
		if (recreated || !m_StatusTintBindingSet)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::Texture_SRV(0, m_EntityIDTexture),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_TintBuffer),
				nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::StatusTintParameters))
			};
			m_StatusTintBindingSet = m_Device->createBindingSet(desc, m_StatusTintBindingLayout);
			if (!m_StatusTintBindingSet)
			{
				m_Errors.Report("failed to create the entity tint bindings");
				return false;
			}
		}
		commandList->writeBuffer(m_TintBuffer, m_TintEntries.data(), m_TintEntries.size() * sizeof(glm::uvec2));

		RenderData::StatusTintParameters parameters = {};
		parameters.Count = static_cast<uint32_t>(m_TintEntries.size());
		nvrhi::GraphicsState state;
		state.pipeline = m_StatusTintPipeline;
		state.framebuffer = m_OverlayFramebuffer;
		state.viewport.addViewportAndScissorRect(viewport);
		state.bindings = { m_StatusTintBindingSet };
		commandList->setGraphicsState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		m_Stats.TintedEntities = parameters.Count;
		return true;
	}

	bool SceneRenderer::DrawMotionView(nvrhi::ICommandList* commandList, const nvrhi::Viewport& viewport)
	{
		if (!m_MotionViewPipeline)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Pixel;
			layout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(0),
				nvrhi::BindingLayoutItem::Texture_SRV(1)
			};
			m_MotionViewLayout = Renderer::GetPipelines().GetBindingLayout(layout);
			nvrhi::IShader* pixelShader = Renderer::GetShaderLibrary().Get("Overlay/MotionView.frag");
			ST_CORE_VERIFY(pixelShader && m_MotionViewLayout, "SceneRenderer: the motion view shader is missing");
			// Blended over the image without the depth attachment the other overlays test against: it reads the depth.
			nvrhi::BlendState::RenderTarget blend;
			blend.setBlendEnable(true)
				.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
				.setDestBlend(nvrhi::BlendFactor::InvSrcAlpha)
				.setSrcBlendAlpha(nvrhi::BlendFactor::One)
				.setDestBlendAlpha(nvrhi::BlendFactor::InvSrcAlpha);
			nvrhi::GraphicsPipelineDesc desc;
			desc.primType = nvrhi::PrimitiveType::TriangleList;
			desc.VS = m_FullscreenVertexShader;
			desc.PS = pixelShader;
			desc.bindingLayouts = { m_MotionViewLayout };
			desc.renderState.rasterState.setCullNone();
			desc.renderState.blendState.setRenderTarget(0, blend);
			desc.renderState.depthStencilState.setDepthTestEnable(false).setDepthWriteEnable(false);
			m_MotionViewPipeline = Renderer::GetPipelines().GetGraphicsPipeline(desc, m_OutputFramebuffer->getFramebufferInfo());
			ST_CORE_VERIFY(m_MotionViewPipeline, "SceneRenderer: failed to create the motion view pipeline");
		}
		if (!m_MotionViewBindingSet)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(0, m_VelocityTexture),
				nvrhi::BindingSetItem::Texture_SRV(1, m_DepthTexture)
			};
			m_MotionViewBindingSet = m_Device->createBindingSet(desc, m_MotionViewLayout);
			if (!m_MotionViewBindingSet)
			{
				m_Errors.Report("failed to create the motion view's bindings");
				return false;
			}
		}
		nvrhi::GraphicsState state;
		state.pipeline = m_MotionViewPipeline;
		state.framebuffer = m_OutputFramebuffer;
		state.viewport.addViewportAndScissorRect(viewport);
		state.bindings = { m_MotionViewBindingSet };
		commandList->setGraphicsState(state);
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		return true;
	}

	void SceneRenderer::DrawDebugLines(nvrhi::ICommandList* commandList, DebugDrawDepth depth, uint32_t firstVertex, uint32_t vertexCount)
	{
		nvrhi::GraphicsState state;
		// Tested against a jittered depth (temporal anti-aliasing): with its bias.
		state.pipeline = depth == DebugDrawDepth::Tested && m_TemporalFrame ? m_JitteredDebugLinePipeline.Get() : m_DebugLinePipelines[static_cast<size_t>(depth)].Get();
		state.framebuffer = m_OverlayFramebuffer;
		state.viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y)));
		state.bindings = { m_DebugLineBindingSet };
		state.vertexBuffers = { nvrhi::VertexBufferBinding { m_DebugLineBuffer, 0, 0 } };
		commandList->setGraphicsState(state);
		commandList->draw(nvrhi::DrawArguments().setVertexCount(vertexCount).setStartVertexLocation(firstVertex));
	}

	void SceneRenderer::DrawDebugTriangles(nvrhi::ICommandList* commandList, DebugDrawDepth depth, uint32_t firstVertex, uint32_t vertexCount)
	{
		nvrhi::GraphicsState state;
		state.pipeline = depth == DebugDrawDepth::Tested && m_TemporalFrame ? m_JitteredDebugTrianglePipeline.Get()
			: m_DebugTrianglePipelines[static_cast<size_t>(depth)].Get();
		state.framebuffer = m_OverlayFramebuffer;
		state.viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y)));
		state.bindings = { m_DebugLineBindingSet };
		state.vertexBuffers = { nvrhi::VertexBufferBinding { m_DebugLineBuffer, 0, 0 } };
		commandList->setGraphicsState(state);
		commandList->draw(nvrhi::DrawArguments().setVertexCount(vertexCount).setStartVertexLocation(firstVertex));
	}

	bool SceneRenderer::DrawSelectionMask(nvrhi::ICommandList* commandList)
	{
		if (!m_SelectionMaskTexture)
		{
			nvrhi::TextureHandle mask = CreateRenderTarget(m_Device, m_ViewportSize.x, m_ViewportSize.y, nvrhi::Format::R8_UNORM,
				m_Specification.DebugName + ".SelectionMask", false);
			nvrhi::FramebufferHandle framebuffer = mask ? m_Device->createFramebuffer(nvrhi::FramebufferDesc()
				.addColorAttachment(mask)
				.setDepthAttachment(nvrhi::FramebufferAttachment().setTexture(m_DepthTexture).setReadOnly(true))) : nullptr;
			if (!mask || !framebuffer)
			{
				m_Errors.Report(fmt::format("failed to create the selection mask for a {}x{} viewport", m_ViewportSize.x, m_ViewportSize.y));
				return false;
			}
			m_SelectionMaskTexture = std::move(mask);
			m_SelectionMaskFramebuffer = std::move(framebuffer);
			m_OutlineMaskBindingSet = nullptr; // Names the mask
		}
		commandList->clearTextureFloat(m_SelectionMaskTexture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
		if (m_SelectionBatches.empty())
			return true;
		nvrhi::GraphicsState state;
		state.framebuffer = m_SelectionMaskFramebuffer;
		state.viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y)));
		state.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable() };
		const uint32_t firstArgument = static_cast<uint32_t>(m_OpaqueBatches.size() + m_TransparentBatches.size() + m_ShadowBatches.size());
		DrawBuckets(commandList, state, m_SelectionBatches, firstArgument,
			[](const SceneDrawBatch& batch)
			{
				PipelineKey key { Pass::SelectionMask, batch.DoubleSided, batch.Mirrored, batch.Skinned };
				key.BoxProjected = batch.BoxProjected;
				return key;
			},
			nullptr, nullptr);
		return true;
	}

	bool SceneRenderer::PrepareEffectPasses(Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, const RenderData::FrameConstants& frame,
		nvrhi::ICommandList* commandList, GPUPassTimer& gpuTimer)
	{
		SceneEffectFrame effectFrame;
		effectFrame.EffectScene = &scene;
		effectFrame.DeviceFrame = Renderer::GetFrameNumber();
		effectFrame.ViewportSize = m_ViewportSize;
		effectFrame.CameraPosition = camera.Position;
		effectFrame.CameraForward = glm::vec3(frame.CameraForward);
		effectFrame.Near = camera.Near;
		effectFrame.Far = camera.Far;
		effectFrame.Orthographic = camera.Orthographic;
		effectFrame.View = frame.View;
		effectFrame.Projection = frame.Projection;
		effectFrame.ViewProjection = frame.ViewProjection;
		effectFrame.UnjitteredViewProjection = frame.UnjitteredViewProjection;
		effectFrame.TemporalFrame = m_TemporalFrame;
		effectFrame.ClipPlane = m_ClipPlane;
		effectFrame.PreExposure = m_PreExposure;
		effectFrame.ExposureBuffer = m_ExposureWritten && !options.HDROutput ? m_ExposureBuffer.Get() : nullptr;
		effectFrame.StepAlpha = scene.GetStepAlpha();
		effectFrame.GlobalIlluminationField = m_FieldFrame;
		effectFrame.EffectsDensity = m_Specification.Quality.EffectsDensity;
		effectFrame.HDROutput = options.HDROutput;
		effectFrame.LightingView = options.LightingView;
		effectFrame.SceneBindingLayout = m_SceneBindingLayout;
		effectFrame.SceneBindingSet = m_SceneBindingSet;
		effectFrame.BindlessLayout = Renderer::GetBindlessTextures().GetLayout();
		effectFrame.BindlessTable = Renderer::GetBindlessTextures().GetTable();
		effectFrame.DepthTexture = m_DepthTexture;
		effectFrame.TranslucentFramebuffer = m_EffectFramebuffer;
		effectFrame.CommandList = commandList;
		effectFrame.GPUTimer = &gpuTimer;
		effectFrame.VisibleTextures = &m_VisibleTextures;
		bool work = false;
		const FrameStageID stage = gpuTimer.GetStage();
		for (size_t pass = 0; pass < m_EffectPasses.size(); pass++)
		{
			const bool prepared = m_EffectPasses[pass]->Prepare(effectFrame);
			m_EffectPassesPrepared[pass] = prepared ? 1 : 0;
			work = work || prepared;
		}
		gpuTimer.Next(stage);
		return work;
	}

	bool SceneRenderer::PrepareOverlayPasses(Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, nvrhi::ICommandList* commandList,
		GPUPassTimer& gpuTimer)
	{
		SceneOverlayFrame frame;
		frame.OverlayScene = options.OverlayScene ? options.OverlayScene : &scene;
		// Camera-relative, as the scene's depth was drawn: world-space overlays keep their precision far from the origin.
		frame.ViewProjection = camera.Projection * GetRelativeView(camera);
		frame.CameraPosition = camera.Position;
		frame.HasCamera = frame.OverlayScene == &scene;
		frame.JitteredDepth = m_TemporalFrame;
		frame.ViewportSize = m_ViewportSize;
		frame.ScreenView = options.ScreenView;
		frame.DrawScreenSpace = options.DrawScreenSpaceText;
		frame.Visibility = { options.ExcludeProxyBits, options.RequireProxyBits };
		frame.CommandList = commandList;
		frame.Atlases = m_FontAtlases.get();
		frame.VisibleTextures = &m_VisibleTextures;
		frame.Stats = &m_Stats.Overlays;
		frame.GPUTimer = &gpuTimer;
		bool draws = false;
		for (const Scope<ISceneOverlayPass>& pass : m_OverlayPasses)
			draws = pass->Prepare(frame) || draws;
		return draws;
	}

	bool SceneRenderer::HasOverlayContent(Scene& scene) const
	{
		for (const Scope<ISceneOverlayPass>& pass : m_OverlayPasses)
		{
			if (pass->HasScreenContent(scene))
				return true;
		}
		return false;
	}

	bool SceneRenderer::NeedsToolPipelines(const SceneRenderOptions& options) const
	{
		return m_Specification.EntityIDs || options.ShowGrid || (options.DebugShapes && !options.DebugShapes->IsEmpty());
	}

	void SceneRenderer::AddToolPipelines(PipelineRequests& pipelines)
	{
		// Blended over the image; depth-tested passes compare against the scene depth without writing it.
		nvrhi::BlendState::RenderTarget blend;
		blend.setBlendEnable(true)
			.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
			.setDestBlend(nvrhi::BlendFactor::InvSrcAlpha)
			.setSrcBlendAlpha(nvrhi::BlendFactor::One)
			.setDestBlendAlpha(nvrhi::BlendFactor::InvSrcAlpha);
		nvrhi::GraphicsPipelineDesc desc;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.VS = m_FullscreenVertexShader;
		desc.PS = m_GridPixelShader;
		desc.bindingLayouts = { m_GridBindingLayout };
		desc.renderState.rasterState.setCullNone();
		desc.renderState.blendState.setRenderTarget(0, blend);
		desc.renderState.depthStencilState.setDepthTestEnable(true).setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		const nvrhi::FramebufferInfo info = nvrhi::FramebufferInfo().addColorFormat(c_OutputFormat).setDepthFormat(c_DepthFormat); // m_OverlayFramebuffer's
		pipelines.Add(desc, info, m_GridPipeline);

		desc.PS = m_OutlinePixelShader;
		desc.bindingLayouts = { m_OutlineBindingLayout };
		desc.renderState.depthStencilState.setDepthTestEnable(false);
		pipelines.Add(desc, info, m_OutlinePipeline);
		desc.PS = m_OutlineMaskPixelShader;
		pipelines.Add(desc, info, m_OutlineMaskPipeline);

		desc.PS = m_StatusTintPixelShader;
		desc.bindingLayouts = { m_StatusTintBindingLayout };
		pipelines.Add(desc, info, m_StatusTintPipeline);

		desc.primType = nvrhi::PrimitiveType::LineList;
		desc.inputLayout = m_DebugLineInputLayout;
		desc.VS = m_DebugLineVertexShader;
		desc.PS = m_DebugLinePixelShader;
		desc.bindingLayouts = { m_DebugLineBindingLayout };
		pipelines.Add(desc, info, m_DebugLinePipelines[static_cast<size_t>(DebugDrawDepth::OnTop)]);
		desc.renderState.depthStencilState.setDepthTestEnable(true);
		pipelines.Add(desc, info, m_DebugLinePipelines[static_cast<size_t>(DebugDrawDepth::Tested)]);
		SetJitteredDepthBias(desc.renderState.rasterState);
		pipelines.Add(desc, info, m_JitteredDebugLinePipeline);

		// Debug triangles: the lines' shaders, filled, from both sides, blended like them.
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.renderState.rasterState = nvrhi::RasterState();
		desc.renderState.rasterState.setCullNone();
		desc.renderState.depthStencilState.setDepthTestEnable(false);
		pipelines.Add(desc, info, m_DebugTrianglePipelines[static_cast<size_t>(DebugDrawDepth::OnTop)]);
		desc.renderState.depthStencilState.setDepthTestEnable(true);
		pipelines.Add(desc, info, m_DebugTrianglePipelines[static_cast<size_t>(DebugDrawDepth::Tested)]);
		SetJitteredDepthBias(desc.renderState.rasterState);
		pipelines.Add(desc, info, m_JitteredDebugTrianglePipeline);
	}

	bool SceneRenderer::RenderOverlays(nvrhi::ICommandList* commandList, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, bool drawText,
		bool drawOverlayPasses)
	{
		// What only tools draw with: a game's frame, whose overlays are its UI, compiles none of it (150 ms where the driver has none of
		// them stored). An editor's first frame has them all compiled, before the first selection or shape needs one.
		if (!m_GridPipeline && NeedsToolPipelines(options))
		{
			PipelineRequests pipelines;
			AddToolPipelines(pipelines);
			const bool created = pipelines.Create(Renderer::GetPipelines());
			ST_CORE_VERIFY(created, "SceneRenderer: failed to create the overlay pipelines");
		}
		const nvrhi::Viewport viewport(static_cast<float>(m_ViewportSize.x), static_cast<float>(m_ViewportSize.y));

		// Tints and the selection outline read the entity-ID buffer: without one (SceneRendererSpecification::EntityIDs) they
		// are left out, and the other overlays drawn.
		const bool entityIDs = m_EntityIDTexture != nullptr;
		bool complete = true;
		if (!entityIDs && (!options.EntityTints.empty() || !options.SelectedEntities.empty()))
		{
			m_Errors.Report("selection outlines and entity tints need the entity-ID buffer, which this renderer does not write");
			complete = false;
		}

		// The shadows and motion views and the tints color the scene itself: the other overlays go over them. Without motion
		// vectors (they could not be made: reported) there is no motion view, nor with a lighting view, drawn in its place
		// (RecordLightingView).
		if (options.ShowShadowView && !DrawShadowView(commandList, options, viewport))
			return false;
		if (options.ShowMotionVectors && m_MotionFrame && options.LightingView == SceneLightingView::None && !DrawMotionView(commandList, viewport))
			return false;
		if (entityIDs && !options.EntityTints.empty() && !DrawEntityTints(commandList, scene, options.EntityTints, viewport))
			return false;
		// The wireframe and culled views draw over the image and its tints, under the other overlays (each reported when it
		// could not be drawn: the image is complete without it).
		if (options.ShowWireframe && !DrawWireframeView(commandList, options))
			complete = false;
		if (options.ShowCulled && !DrawCulledView(commandList, options))
			complete = false;

		if (options.ShowGrid)
		{
			RenderData::GridParameters parameters = {};
			parameters.MinorColor = options.GridMinorColor;
			parameters.MajorColor = options.GridMajorColor;
			// The plane's two axes: (X, Z) on the ground, (X, Y) in front, (Z, Y) at the side.
			parameters.AxisUColor = options.GridPlane == SceneGridPlane::YZ ? options.GridAxisZColor : options.GridAxisXColor;
			parameters.AxisVColor = options.GridPlane == SceneGridPlane::XZ ? options.GridAxisZColor : options.GridAxisYColor;
			parameters.Spacing = std::max(options.GridSpacing, 1e-4f);
			// At least two lines per level: each level's spacing grows by it.
			parameters.MajorEvery = static_cast<float>(std::max(options.GridMajorEvery, 2u));
			parameters.FadeDistance = options.GridFadeDistance > 0.0f ? std::max(options.GridFadeDistance, 1e-3f) : 0.0f;
			// The shader's c_BehindScene added to the plane makes the grid the scene's backdrop.
			parameters.Plane = static_cast<float>(options.GridPlane) + (options.GridBehindScene ? 4.0f : 0.0f);
			nvrhi::GraphicsState state;
			state.pipeline = m_GridPipeline;
			state.framebuffer = m_OverlayFramebuffer;
			state.viewport.addViewportAndScissorRect(viewport);
			state.bindings = { m_GridBindingSet };
			commandList->setGraphicsState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		}

		// Both depth modes of lines and triangles share one upload: tested lines, lines on top, tested triangles, triangles on top.
		uint32_t testedVertices = 0;
		uint32_t onTopVertices = 0;
		uint32_t testedTriangleVertices = 0;
		uint32_t onTopTriangleVertices = 0;
		if (options.DebugShapes && !options.DebugShapes->IsEmpty())
		{
			const std::span<const DebugLineVertex> tested = options.DebugShapes->GetLines(DebugDrawDepth::Tested);
			const std::span<const DebugLineVertex> onTop = options.DebugShapes->GetLines(DebugDrawDepth::OnTop);
			const std::span<const DebugLineVertex> testedTriangles = options.DebugShapes->GetTriangles(DebugDrawDepth::Tested);
			const std::span<const DebugLineVertex> onTopTriangles = options.DebugShapes->GetTriangles(DebugDrawDepth::OnTop);
			bool recreated = false;
			if (!EnsureBufferCapacity(m_DebugLineBuffer, tested.size() + onTop.size() + testedTriangles.size() + onTopTriangles.size(), sizeof(DebugLineVertex),
				"DebugLines", recreated, BufferKind::Vertex))
				return false;
			// Camera-relative, as the scene's shaders draw (the subtraction in double for lines far from the origin).
			m_DebugLineScratch.assign(tested.begin(), tested.end());
			m_DebugLineScratch.insert(m_DebugLineScratch.end(), onTop.begin(), onTop.end());
			m_DebugLineScratch.insert(m_DebugLineScratch.end(), testedTriangles.begin(), testedTriangles.end());
			m_DebugLineScratch.insert(m_DebugLineScratch.end(), onTopTriangles.begin(), onTopTriangles.end());
			const glm::dvec3 cameraPosition(camera.Position);
			for (DebugLineVertex& vertex : m_DebugLineScratch)
				vertex.Position = glm::vec3(glm::dvec3(vertex.Position) - cameraPosition);
			if (!m_DebugLineScratch.empty())
				commandList->writeBuffer(m_DebugLineBuffer, m_DebugLineScratch.data(), m_DebugLineScratch.size() * sizeof(DebugLineVertex), 0);
			testedVertices = static_cast<uint32_t>(tested.size());
			onTopVertices = static_cast<uint32_t>(onTop.size());
			testedTriangleVertices = static_cast<uint32_t>(testedTriangles.size());
			onTopTriangleVertices = static_cast<uint32_t>(onTopTriangles.size());
			m_Stats.DebugLines = (testedVertices + onTopVertices) / 2;
			m_Stats.DebugTriangles = (testedTriangleVertices + onTopTriangleVertices) / 3;
		}
		// Triangles beneath the lines of their mode, so that a surface's outline stays crisp over its fill.
		if (testedTriangleVertices > 0)
			DrawDebugTriangles(commandList, DebugDrawDepth::Tested, testedVertices + onTopVertices, testedTriangleVertices);
		if (testedVertices > 0)
			DrawDebugLines(commandList, DebugDrawDepth::Tested, 0, testedVertices);
		if (drawText)
			m_TextRenderer->Draw(commandList, m_OverlayFramebuffer, false, m_TemporalFrame);
		// The game UI placed in the scene, with the world-space text.
		if (drawOverlayPasses)
		{
			for (const Scope<ISceneOverlayPass>& pass : m_OverlayPasses)
				pass->DrawWorld(commandList, m_OverlayFramebuffer);
		}

		// Selection outline from the entity-ID buffer (ids + 1, sorted for the shader's binary search). The sorted list and its
		// upload are kept while the same entities of the same scene stay selected and no entity was created or destroyed
		// (which would change which of them are valid).
		const bool selectionChanged = m_SelectionSceneId != m_RenderSceneId || m_SelectionHierarchyVersion != scene.GetHierarchyVersion()
			|| !std::equal(options.SelectedEntities.begin(), options.SelectedEntities.end(), m_SelectionEntities.begin(), m_SelectionEntities.end());
		if (selectionChanged)
		{
			m_SelectionSceneId = m_RenderSceneId;
			m_SelectionHierarchyVersion = scene.GetHierarchyVersion();
			m_SelectionEntities.assign(options.SelectedEntities.begin(), options.SelectedEntities.end());
			m_SelectionIDs.clear();
			for (const Entity& entity : options.SelectedEntities)
			{
				if (entity.GetScene() == &scene && entity.IsValid())
					m_SelectionIDs.push_back(static_cast<uint32_t>(entity.GetHandle()) + 1);
			}
			std::sort(m_SelectionIDs.begin(), m_SelectionIDs.end());
			m_SelectionIDs.erase(std::unique(m_SelectionIDs.begin(), m_SelectionIDs.end()), m_SelectionIDs.end());
			m_SelectionUploaded = false;
		}
		if (entityIDs && !m_SelectionIDs.empty())
		{
			bool recreated = false;
			if (!EnsureBufferCapacity(m_SelectionBuffer, m_SelectionIDs.size(), sizeof(uint32_t), "Selection", recreated))
				return false;
			if (recreated || !m_OutlineBindingSet)
			{
				nvrhi::BindingSetDesc desc;
				desc.bindings = {
					nvrhi::BindingSetItem::Texture_SRV(0, m_EntityIDTexture),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_SelectionBuffer),
					nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::OutlineParameters))
				};
				m_OutlineBindingSet = m_Device->createBindingSet(desc, m_OutlineBindingLayout);
				if (!m_OutlineBindingSet)
				{
					m_Errors.Report("failed to create the selection outline bindings");
					return false;
				}
			}
			if (recreated || !m_SelectionUploaded)
			{
				commandList->writeBuffer(m_SelectionBuffer, m_SelectionIDs.data(), m_SelectionIDs.size() * sizeof(uint32_t));
				m_SelectionUploaded = true;
			}
			// The jittered entity IDs would move the outline by a pixel from frame to frame: it follows the selection mask.
			const bool masked = m_TemporalFrame;
			if (masked)
			{
				if (!DrawSelectionMask(commandList))
					return false;
				if (recreated || !m_OutlineMaskBindingSet)
				{
					nvrhi::BindingSetDesc desc;
					desc.bindings = {
						nvrhi::BindingSetItem::Texture_SRV(0, m_SelectionMaskTexture),
						nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_SelectionBuffer),
						nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::OutlineParameters))
					};
					m_OutlineMaskBindingSet = m_Device->createBindingSet(desc, m_OutlineBindingLayout);
					if (!m_OutlineMaskBindingSet)
					{
						m_Errors.Report("failed to create the selection outline bindings");
						return false;
					}
				}
			}

			RenderData::OutlineParameters parameters = {};
			parameters.Color = options.SelectionColor;
			parameters.Width = static_cast<int32_t>(std::clamp(options.OutlineWidth, 1u, 8u));
			parameters.SelectedCount = static_cast<uint32_t>(m_SelectionIDs.size());
			nvrhi::GraphicsState state;
			state.pipeline = masked ? m_OutlineMaskPipeline : m_OutlinePipeline;
			state.framebuffer = m_OverlayFramebuffer;
			state.viewport.addViewportAndScissorRect(viewport);
			state.bindings = { masked ? m_OutlineMaskBindingSet : m_OutlineBindingSet };
			commandList->setGraphicsState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
			m_Stats.OutlinedEntities = parameters.SelectedCount;
		}

		if (onTopTriangleVertices > 0)
			DrawDebugTriangles(commandList, DebugDrawDepth::OnTop, testedVertices + onTopVertices + testedTriangleVertices, onTopTriangleVertices);
		if (onTopVertices > 0)
			DrawDebugLines(commandList, DebugDrawDepth::OnTop, testedVertices, onTopVertices);
		if (drawText)
			m_TextRenderer->Draw(commandList, m_OverlayFramebuffer, true, false); // The HUD goes over everything
		// The game UI over the HUD text.
		if (drawOverlayPasses)
		{
			for (const Scope<ISceneOverlayPass>& pass : m_OverlayPasses)
				pass->Draw(commandList, m_OverlayFramebuffer);
		}
		return complete;
	}

	Entity SceneRenderer::GetEntityAt(Scene& scene, uint32_t x, uint32_t y)
	{
		Scope<TextureReadback> readback = ReadEntityIDAsync(x, y);
		if (!readback)
			return {};
		readback->Wait();
		ReadbackImage image;
		if (!readback->GetResult(image) || image.BytesPerPixel != sizeof(uint32_t) || image.Pixels.size() < sizeof(uint32_t))
			return {};

		uint32_t id = 0;
		std::memcpy(&id, image.Pixels.data(), sizeof(uint32_t));
		return GetEntityFromID(scene, id);
	}

	Scope<TextureReadback> SceneRenderer::ReadEntityIDAsync(uint32_t x, uint32_t y)
	{
		if (!m_HasRenderedFrame || !m_EntityIDTexture || x >= m_ViewportSize.x || y >= m_ViewportSize.y)
			return nullptr;

		TextureReadbackRegion region;
		region.X = x;
		region.Y = y;
		region.Width = 1;
		region.Height = 1;
		std::string error;
		Scope<TextureReadback> readback = TextureReadback::Create(m_EntityIDTexture, region, &error);
		if (!readback)
			m_Errors.Report(fmt::format("reading the entity ID at ({}, {}) failed: {}", x, y, error));
		return readback;
	}

	Scope<TextureReadback> SceneRenderer::ReadEntityIDRegionAsync(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
	{
		if (!m_HasRenderedFrame || !m_EntityIDTexture || x >= m_ViewportSize.x || y >= m_ViewportSize.y || width == 0 || height == 0)
			return nullptr;

		TextureReadbackRegion region;
		region.X = x;
		region.Y = y;
		region.Width = std::min(width, m_ViewportSize.x - x);
		region.Height = std::min(height, m_ViewportSize.y - y);
		std::string error;
		Scope<TextureReadback> readback = TextureReadback::Create(m_EntityIDTexture, region, &error);
		if (!readback)
			m_Errors.Report(fmt::format("reading the entity IDs of {}x{} pixels at ({}, {}) failed: {}", region.Width, region.Height, x, y, error));
		return readback;
	}

	Entity SceneRenderer::GetEntityFromID(Scene& scene, uint32_t id)
	{
		// The prepass writes the entity handle + 1, so 0 means that nothing was drawn.
		if (id == 0)
			return {};
		const entt::entity handle = static_cast<entt::entity>(id - 1);
		if (!scene.GetRegistry().valid(handle))
			return {};
		return Entity(handle, &scene);
	}

}
