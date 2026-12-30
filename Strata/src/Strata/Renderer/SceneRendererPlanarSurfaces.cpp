#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Core/Assert.h"
#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>

// Planar reflections on surfaces (DeveloperGuide "Planar reflections"): in a frame that shows a plane the prepass writes the surface
// target, and a compute pass lays the planes' pictures on the surfaces that take them (Effects/PlanarSurfaces.comp), at full
// resolution, in a target of its own that the forward pass reads as it reads screen-space reflections (SRV 18). Those join it where
// the planes leave them room (Effects/PlanarSurfacesMerge.comp). SceneRendererPlanarReflections.cpp draws the pictures.

namespace Strata
{

	namespace
	{

		// The reflected luminance (pre-exposed) times the weight, and the weight.
		constexpr nvrhi::Format c_PlanarSurfaceFormat = nvrhi::Format::RGBA16_FLOAT;
		constexpr nvrhi::Format c_PlanarMotionFormat = nvrhi::Format::R32_UINT; // Two halves
		constexpr uint32_t c_GroupSize = 8;
		// PlanarReflection::Blurred and Nearness, whose alpha is the share of a texel that belongs to the mirror.
		constexpr nvrhi::Format c_PictureLevelFormat = nvrhi::Format::RGBA16_FLOAT;
		constexpr uint32_t c_MaxPictureLevels = 8; // The last 256 of the picture's texels wide

		static_assert(RenderData::c_MaxPlanarSurfaces == SceneRendererSpecification::c_MaxPlanarReflections);

	}

	bool SceneRenderer::PreparePlanarSurfaces(bool atOnce)
	{
		PipelineCache& pipelines = Renderer::GetPipelines();
		if (!m_PlanarMergeLayout)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Compute;
			layout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(23),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(27)
			};
			for (uint32_t slot = 0; slot < RenderData::c_MaxPlanarSurfaces * 2; slot++)
				layout.addItem(nvrhi::BindingLayoutItem::Texture_SRV(28 + slot));
			for (uint32_t slot = 0; slot < RenderData::c_MaxPlanarSurfaces * 2; slot++)
				layout.addItem(nvrhi::BindingLayoutItem::Texture_SRV(40 + slot));
			layout.addItem(nvrhi::BindingLayoutItem::Sampler(8));
			layout.addItem(nvrhi::BindingLayoutItem::Sampler(9));
			layout.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0));
			nvrhi::BindingLayoutDesc movingLayout = layout;
			for (uint32_t slot = 0; slot < RenderData::c_MaxPlanarSurfaces; slot++)
				movingLayout.addItem(nvrhi::BindingLayoutItem::Texture_SRV(36 + slot));
			movingLayout.addItem(nvrhi::BindingLayoutItem::Texture_SRV(24));
			movingLayout.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(66));
			movingLayout.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
			nvrhi::BindingLayoutDesc mergeLayout;
			mergeLayout.visibility = nvrhi::ShaderType::Compute;
			mergeLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(23),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(27),
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Sampler(8),
				nvrhi::BindingLayoutItem::Texture_UAV(0)
			};
			nvrhi::BindingLayoutDesc pictureLayout;
			pictureLayout.visibility = nvrhi::ShaderType::Compute;
			pictureLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(27),
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Texture_SRV(32),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(1),
				nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::PlanarPictureParameters))
			};
			nvrhi::BindingLayoutDesc levelLayout;
			levelLayout.visibility = nvrhi::ShaderType::Compute;
			levelLayout.bindings = {
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Texture_SRV(32),
				nvrhi::BindingLayoutItem::Sampler(8),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(1)
			};
			ShaderLibrary& shaders = Renderer::GetShaderLibrary();
			m_PlanarSurfaceShaders = { shaders.Get("Effects/PlanarSurfaces.comp"), shaders.Get("Effects/PlanarSurfacesMotion.comp") };
			m_PlanarMergeShaders = { shaders.Get("Effects/PlanarSurfacesMerge.comp"), shaders.Get("Effects/PlanarSurfacesMergeTraced.comp") };
			m_PlanarTemporalShader = shaders.Get("PostProcess/TAAPlanar.comp");
			m_PlanarPictureShaders = { shaders.Get("Effects/PlanarPicture.comp"), shaders.Get("Effects/PlanarPictureDownsample.comp") };
			m_PlanarPictureLayouts = { pipelines.GetBindingLayout(pictureLayout), pipelines.GetBindingLayout(levelLayout) };
			m_PlanarSurfaceLayouts = { pipelines.GetBindingLayout(layout), pipelines.GetBindingLayout(movingLayout) };
			m_PlanarMergeLayout = pipelines.GetBindingLayout(mergeLayout);
			// The resolve's own (SceneRenderer::Initialize), and what tells it of the reflections.
			nvrhi::BindingLayoutDesc temporalLayout = *m_TemporalBindingLayout->getDesc();
			for (const uint32_t slot : { 27u, 28u, 29u })
				temporalLayout.addItem(nvrhi::BindingLayoutItem::Texture_SRV(slot));
			m_PlanarTemporalLayout = pipelines.GetBindingLayout(temporalLayout);
			ST_CORE_VERIFY(m_PlanarSurfaceShaders[0] && m_PlanarSurfaceShaders[1] && m_PlanarMergeShaders[0] && m_PlanarMergeShaders[1] && m_PlanarTemporalShader && m_PlanarSurfaceLayouts[0]
				&& m_PlanarSurfaceLayouts[1] && m_PlanarMergeLayout && m_PlanarTemporalLayout && m_PlanarPictureShaders[0] && m_PlanarPictureShaders[1]
				&& m_PlanarPictureLayouts[0] && m_PlanarPictureLayouts[1],
				"SceneRenderer: the planar reflections' shaders are missing");
		}
		const bool moving = m_TemporalFrame;
		const auto makeTarget = [this](nvrhi::TextureHandle& target, nvrhi::Format format, const char* name)
		{
			if (target)
				return true;
			nvrhi::TextureDesc desc;
			desc.width = m_ViewportSize.x;
			desc.height = m_ViewportSize.y;
			desc.format = format;
			desc.isUAV = true;
			desc.debugName = m_Specification.DebugName + name;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			target = m_Device->createTexture(desc);
			return target != nullptr;
		};
		const bool targets = makeTarget(m_PlanarSurfaceTexture, c_PlanarSurfaceFormat, ".PlanarSurfaces")
			&& (!moving || makeTarget(m_PlanarMotionTexture, c_PlanarMotionFormat, ".PlanarMotion"));
		if (!targets || !EnsurePlanarSurfaceBuffer() || !EnsureSurfaceTarget(m_MotionFrame))
		{
			m_Errors.Report(fmt::format("failed to create the planar reflections' targets for a {}x{} viewport; rendering without them", m_ViewportSize.x,
				m_ViewportSize.y));
			return false;
		}
		if (atOnce)
			return true;
		// Compiled on workers while no plane shows: the passes, and the prepass's forms that write the surface target.
		if (!m_PlanarSurfacePipelines[moving ? 1 : 0])
		{
			bool ready = pipelines.PrepareComputePipeline(GetPlanarSurfaceDesc(moving));
			ready = pipelines.PrepareComputePipeline(GetPlanarPictureDesc(false)) && ready;
			ready = pipelines.PrepareComputePipeline(GetPlanarPictureDesc(true)) && ready;
			ready = pipelines.PrepareComputePipeline(GetClippedDenoiseDesc()) && ready; // The mirrored views' own: the occlusion by the mirror's surface
			ready = pipelines.PrepareComputePipeline(GetPlanarMergeDesc(false)) && ready;
			ready = (!m_TracedReflectionsWanted || pipelines.PrepareComputePipeline(GetPlanarMergeDesc(true))) && ready;
			ready = (!moving || pipelines.PrepareComputePipeline(GetPlanarTemporalDesc())) && ready;
			if (!ready)
				return false;
			CreatePlanarSurfacePipelines(moving);
		}
		if (m_PlanarSurfaceForms != (m_MotionFrame ? SurfaceForms::Moving : SurfaceForms::Still))
		{
			if (m_RenderCount <= *m_PlanarFormRenders[m_MotionFrame ? 1 : 0])
				return false;
			bool ready = true;
			for (const auto& [key, pipeline] : m_ScenePipelines)
				ready = PrepareSurfaceTwin(key, GetFramePipelineForms()) && ready;
			if (!ready)
				return false;
			m_PlanarSurfaceForms = m_MotionFrame ? SurfaceForms::Moving : SurfaceForms::Still;
		}
		return true;
	}

	bool SceneRenderer::PrepareSurfaceTwin(const PipelineKey& key, const PipelineForms& forms)
	{
		if (key.PassType != Pass::Prepass || key.Velocity != m_MotionFrame || m_ReflectionFrame || !m_SurfaceTexture)
			return true;
		PipelineKey twin = key;
		twin.Surface = !key.Surface;
		twin.AreaLights = m_AreaLightsFrame && twin.Surface && twin.Velocity;
		twin.MaterialForms = GetMaterialForms(twin, forms);
		return PrepareScenePipeline(twin);
	}

	nvrhi::ComputePipelineDesc SceneRenderer::GetPlanarSurfaceDesc(bool moving) const
	{
		const size_t form = moving ? 1 : 0;
		return nvrhi::ComputePipelineDesc().setComputeShader(m_PlanarSurfaceShaders[form]).addBindingLayout(m_PlanarSurfaceLayouts[form]);
	}

	nvrhi::ComputePipelineDesc SceneRenderer::GetPlanarTemporalDesc() const
	{
		return nvrhi::ComputePipelineDesc().setComputeShader(m_PlanarTemporalShader).addBindingLayout(m_PlanarTemporalLayout);
	}

	nvrhi::ComputePipelineDesc SceneRenderer::GetPlanarMergeDesc(bool traced) const
	{
		return nvrhi::ComputePipelineDesc().setComputeShader(m_PlanarMergeShaders[traced ? 1 : 0]).addBindingLayout(m_PlanarMergeLayout);
	}

	nvrhi::ComputePipelineDesc SceneRenderer::GetPlanarPictureDesc(bool downsample) const
	{
		const size_t form = downsample ? 1 : 0;
		return nvrhi::ComputePipelineDesc().setComputeShader(m_PlanarPictureShaders[form]).addBindingLayout(m_PlanarPictureLayouts[form]);
	}

	void SceneRenderer::CreatePlanarSurfacePipelines(bool moving)
	{
		PipelineCache& pipelines = Renderer::GetPipelines();
		nvrhi::ComputePipelineHandle& pipeline = m_PlanarSurfacePipelines[moving ? 1 : 0];
		pipeline = pipelines.GetComputePipeline(GetPlanarSurfaceDesc(moving));
		m_PlanarPicturePipelines = { pipelines.GetComputePipeline(GetPlanarPictureDesc(false)), pipelines.GetComputePipeline(GetPlanarPictureDesc(true)) };
		if (moving)
			m_PlanarTemporalPipeline = pipelines.GetComputePipeline(GetPlanarTemporalDesc());
		ST_CORE_VERIFY(pipeline && m_PlanarPicturePipelines[0] && m_PlanarPicturePipelines[1] && (!moving || m_PlanarTemporalPipeline), "SceneRenderer: failed to create the planar reflections' pipelines");
	}

	RenderData::PlanarSurfaceData SceneRenderer::GetPlanarSurfaceData(const PlanarReflection& reflection, const PlanarReflectionComponent& component,
		const SceneCamera& camera) const
	{
		const auto finiteIn = [](float value, float low, float high, float fallback) { return std::isfinite(value) ? std::clamp(value, low, high) : fallback; };
		RenderData::PlanarSurfaceData data;
		// The camera's position, which every position of its frame is relative to, and its mirror image; in double, as they may be far from
		// the origin. The picture was drawn from that image rounded to a float, a fraction of a millimeter beside it kilometers out: it
		// is taken to be the mirror's exactly, so that each pixel still finds its own texel's center.
		const glm::dvec3 origin(camera.Position);
		const PlanarReflectionOrder::Plane& plane = reflection.Plane;
		const double distance = PlanarReflectionOrder::GetDistance(plane, origin);
		const glm::dvec2 jitter = glm::dvec2(reflection.Jitter.x, -reflection.Jitter.y) * 2.0 / glm::dvec2(reflection.Size);
		const glm::dmat4 viewProjection = glm::translate(glm::dmat4(1.0), glm::dvec3(jitter, 0.0)) * glm::dmat4(reflection.Camera.Projection)
			* glm::dmat4(GetRelativeView(reflection.Camera)) * glm::translate(glm::dmat4(1.0), 2.0 * distance * glm::dvec3(plane.Normal));
		data.ViewProjection = glm::mat4(viewProjection);
		data.InverseViewProjection = glm::mat4(glm::inverse(viewProjection));
		data.Plane = glm::vec4(plane.Normal, static_cast<float>(distance));
		// The rows of the rectangle's inverse: along each half edge a point counts from -1 to 1, whatever angle they stand at.
		const glm::dvec3 center = plane.Center - origin;
		const auto row = [&center](const glm::dvec3& half, const glm::dvec3& across)
		{
			const glm::dvec3 axis = across / glm::dot(half, across);
			return glm::vec4(glm::vec3(axis), static_cast<float>(-glm::dot(axis, center)));
		};
		data.RowX = row(glm::dvec3(plane.HalfX), glm::cross(glm::dvec3(plane.HalfZ), glm::dvec3(plane.Normal)));
		data.RowZ = row(glm::dvec3(plane.HalfZ), glm::cross(glm::dvec3(plane.HalfX), glm::dvec3(plane.Normal)));
		// The blend ends where the rectangle does, so its middle takes the whole reflection however long BlendDistance is.
		const float reach = std::min(1.0f / glm::length(glm::vec3(data.RowX)), 1.0f / glm::length(glm::vec3(data.RowZ)));
		constexpr float c_Smoothest = 0.01f; // Of 0 a perfect mirror still takes the reflection
		data.Limits = glm::vec4(finiteIn(component.BlendDistance, 0.0f, reach, 0.0f), finiteIn(component.Thickness, 0.0001f, 1.0e6f, 0.05f),
			finiteIn(component.MaxRoughness, c_Smoothest, 1.0f, 0.5f), finiteIn(component.Distortion, 0.0f, 10.0f, 1.0f));
		data.Size = glm::vec4(glm::vec2(reflection.Size), 1.0f / glm::vec2(reflection.Size));
		// All of the levels, whatever MaxRoughness: how wide a lobe a surface reads is not bounded by it (waves too small to see make water
		// rougher than its material, which its weight goes by), nor by the picture's size where the view is orthographic, and what no
		// dispatch wrote holds anything.
		const uint32_t levels = reflection.Blurred ? reflection.Blurred->getDesc().mipLevels : 0;
		data.Shown = glm::vec4(reflection.Fade, reflection.Motion ? 1.0f : 0.0f, static_cast<float>(levels), 0.0f);
		// The previous frame as the plane had it: its view of what moved with the plane since.
		const auto stand = [](const PlanarReflectionOrder::Plane& at)
		{
			const glm::dvec3 along = glm::normalize(glm::dvec3(at.HalfX));
			const glm::dvec3 up(at.Normal);
			return glm::dmat4(glm::dvec4(along, 0.0), glm::dvec4(up, 0.0), glm::dvec4(glm::cross(along, up), 0.0), glm::dvec4(at.Center, 1.0));
		};
		const glm::dmat4 moved = reflection.Motion ? stand(reflection.PreviousPlane) * glm::inverse(stand(plane)) : glm::dmat4(1.0);
		const glm::dvec3 previousOrigin(m_MotionCamera.Position);
		data.PreviousViewProjection = glm::mat4(glm::dmat4(m_MotionCamera.Projection) * glm::dmat4(m_MotionCamera.RelativeView)
			* glm::translate(glm::dmat4(1.0), -previousOrigin) * moved * glm::translate(glm::dmat4(1.0), origin));
		data.PreviousCamera = glm::vec4(glm::vec3(glm::dvec3(glm::inverse(moved) * glm::dvec4(previousOrigin, 1.0)) - origin), 0.0f);
		return data;
	}

	bool SceneRenderer::EnsurePlanarSurfaceBuffer()
	{
		if (!m_PlanarSurfaceBuffer)
		{
			m_PlanarSurfaceBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
				.setByteSize(sizeof(RenderData::PlanarSurfaceBuffer))
				.setStructStride(sizeof(glm::vec4))
				.setInitialState(nvrhi::ResourceStates::ShaderResource)
				.setKeepInitialState(true)
				.setDebugName(m_Specification.DebugName + ".PlanarSurfaces"));
		}
		return m_PlanarSurfaceBuffer != nullptr;
	}

	bool SceneRenderer::EnsurePictureLevels(PlanarView& planarView, const PlanarReflection& reflection)
	{
		const uint32_t width = std::max(1u, (reflection.Size.x + 1) / 2);
		const uint32_t height = std::max(1u, (reflection.Size.y + 1) / 2);
		const bool fits = planarView.Blurred && planarView.Blurred->getDesc().width == width && planarView.Blurred->getDesc().height == height;
		const std::array<nvrhi::ITexture*, 4> read = { reflection.Color, reflection.Depth, m_DepthTexture, m_NormalTexture };
		if (fits && !planarView.LevelSets.empty() && planarView.LevelsBound == read)
			return true;
		std::vector<nvrhi::ResourceHandle> released(planarView.LevelSets.begin(), planarView.LevelSets.end());
		planarView.LevelSets.clear();
		if (!fits)
		{
			released.insert(released.end(), { planarView.Blurred.Get(), planarView.Nearness.Get() });
			nvrhi::TextureDesc desc;
			desc.width = width;
			desc.height = height;
			desc.mipLevels = 1;
			while (desc.mipLevels < c_MaxPictureLevels && std::min(width, height) >> desc.mipLevels > 0)
				desc.mipLevels++;
			desc.format = c_PictureLevelFormat;
			desc.isUAV = true;
			desc.debugName = m_Specification.DebugName + ".PlanarPicture";
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			planarView.Blurred = m_Device->createTexture(desc);
			desc.debugName = m_Specification.DebugName + ".PlanarNearness";
			planarView.Nearness = m_Device->createTexture(desc);
		}
		Renderer::ReleaseDeferred(std::move(released));
		if (planarView.Blurred && planarView.Nearness)
		{
			const auto level = [](uint32_t index) { return nvrhi::TextureSubresourceSet(index, 1, 0, 1); };
			for (uint32_t index = 0; index < planarView.Blurred->getDesc().mipLevels; index++)
			{
				nvrhi::BindingSetDesc set;
				if (index == 0)
				{
					set.bindings = {
						nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
						nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
						nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
						nvrhi::BindingSetItem::StructuredBuffer_SRV(27, m_PlanarSurfaceBuffer),
						nvrhi::BindingSetItem::Texture_SRV(28, reflection.Color),
						nvrhi::BindingSetItem::Texture_SRV(32, reflection.Depth),
						nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::PlanarPictureParameters))
					};
				}
				else
				{
					set.bindings = {
						nvrhi::BindingSetItem::Texture_SRV(28, planarView.Blurred, nvrhi::Format::UNKNOWN, level(index - 1)),
						nvrhi::BindingSetItem::Texture_SRV(32, planarView.Nearness, nvrhi::Format::UNKNOWN, level(index - 1)),
						nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler)
					};
				}
				set.addItem(nvrhi::BindingSetItem::Texture_UAV(0, planarView.Blurred, nvrhi::Format::UNKNOWN, level(index)));
				set.addItem(nvrhi::BindingSetItem::Texture_UAV(1, planarView.Nearness, nvrhi::Format::UNKNOWN, level(index)));
				nvrhi::BindingSetHandle created = m_Device->createBindingSet(set, m_PlanarPictureLayouts[index == 0 ? 0 : 1]);
				if (!created)
					break;
				planarView.LevelSets.push_back(std::move(created));
			}
			if (planarView.LevelSets.size() == planarView.Blurred->getDesc().mipLevels)
			{
				planarView.LevelsBound = read;
				return true;
			}
		}
		// What was made is of no use, and in no command list yet: the next frame tries again.
		planarView.Blurred = nullptr;
		planarView.Nearness = nullptr;
		planarView.LevelSets.clear();
		m_Errors.Report(fmt::format("failed to create the blurred levels of a {}x{} planar reflection; rough surfaces show it sharp", reflection.Size.x, reflection.Size.y));
		return false;
	}

	void SceneRenderer::BlurPlanarPicture(nvrhi::ICommandList* commandList, uint32_t plane)
	{
		const PlanarPicture& picture = m_PlanarPictures[plane];
		if (!picture.Blurred)
			return;
		const PlanarView& view = m_PlanarViews[picture.View];
		const nvrhi::TextureDesc& desc = picture.Blurred->getDesc();
		const RenderData::PlanarPictureParameters parameters { plane };
		const auto levels = static_cast<uint32_t>(m_PlanarSurfaces.Planes[plane].Shown.z);
		for (uint32_t level = 0; level < levels; level++)
		{
			nvrhi::ComputeState state;
			state.pipeline = m_PlanarPicturePipelines[level == 0 ? 0 : 1];
			state.bindings = { view.LevelSets[level] };
			commandList->setComputeState(state);
			if (level == 0)
				commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch((std::max(1u, desc.width >> level) + c_GroupSize - 1) / c_GroupSize, (std::max(1u, desc.height >> level) + c_GroupSize - 1) / c_GroupSize, 1);
		}
	}

	bool SceneRenderer::ComposePlanarSurfaces(nvrhi::ICommandList* commandList)
	{
		ST_PROFILE_FUNCTION();
		const size_t form = m_TemporalFrame ? 1 : 0;
		if (!m_PlanarSurfacePipelines[form])
			CreatePlanarSurfacePipelines(m_TemporalFrame);
		const uint32_t count = m_PlanarSurfaces.Counts.x;

		// The textures change only as planes take other views, or the targets another size.
		std::array<nvrhi::ITexture*, c_PlanarSetTextures> textures = { m_DepthTexture, m_SurfaceTexture, m_NormalTexture };
		for (uint32_t plane = 0; plane < RenderData::c_MaxPlanarSurfaces; plane++)
		{
			textures[3 + plane] = plane < count ? m_PlanarPictures[plane].Color : Renderer::GetBlackTexture();
			textures[3 + RenderData::c_MaxPlanarSurfaces + plane] = plane < count ? m_PlanarPictures[plane].Depth : Renderer::GetBlackTexture();
			textures[3 + 3 * RenderData::c_MaxPlanarSurfaces + plane] = plane < count && m_PlanarPictures[plane].Blurred ? m_PlanarPictures[plane].Blurred : Renderer::GetBlackTexture();
			textures[3 + 4 * RenderData::c_MaxPlanarSurfaces + plane] = plane < count && m_PlanarPictures[plane].Blurred ? m_PlanarPictures[plane].Nearness : Renderer::GetBlackTexture();
			if (m_TemporalFrame)
				textures[3 + 2 * RenderData::c_MaxPlanarSurfaces + plane] = plane < count && m_PlanarPictures[plane].Motion ? m_PlanarPictures[plane].Motion : Renderer::GetBlackTexture();
		}
		if (m_TemporalFrame)
			textures.back() = m_VelocityTexture;
		nvrhi::IBuffer* materialViews = m_TemporalFrame ? m_MaterialViewBuffer.Get() : nullptr;
		if (!m_PlanarSurfaceSet || textures != m_PlanarSetBound || materialViews != m_PlanarSetMaterialViews)
		{
			nvrhi::BindingSetDesc set;
			set.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, textures[0]),
				nvrhi::BindingSetItem::Texture_SRV(23, textures[1]),
				nvrhi::BindingSetItem::Texture_SRV(26, textures[2]),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(27, m_PlanarSurfaceBuffer)
			};
			for (uint32_t slot = 0; slot < RenderData::c_MaxPlanarSurfaces * 2; slot++)
				set.addItem(nvrhi::BindingSetItem::Texture_SRV(28 + slot, textures[3 + slot]));
			for (uint32_t slot = 0; slot < RenderData::c_MaxPlanarSurfaces * 2; slot++)
				set.addItem(nvrhi::BindingSetItem::Texture_SRV(40 + slot, textures[3 + 3 * RenderData::c_MaxPlanarSurfaces + slot]));
			set.addItem(nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler));
			set.addItem(nvrhi::BindingSetItem::Sampler(9, m_MaterialSamplers[static_cast<size_t>(TextureFilter::Linear) * 3 + static_cast<size_t>(TextureWrap::Clamp)]));
			set.addItem(nvrhi::BindingSetItem::Texture_UAV(0, m_PlanarSurfaceTexture));
			if (m_TemporalFrame)
			{
				for (uint32_t slot = 0; slot < RenderData::c_MaxPlanarSurfaces; slot++)
					set.addItem(nvrhi::BindingSetItem::Texture_SRV(36 + slot, textures[3 + 2 * RenderData::c_MaxPlanarSurfaces + slot]));
				set.addItem(nvrhi::BindingSetItem::Texture_SRV(24, m_VelocityTexture));
				set.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(66, materialViews));
				set.addItem(nvrhi::BindingSetItem::Texture_UAV(1, m_PlanarMotionTexture));
			}
			nvrhi::BindingSetHandle created = m_Device->createBindingSet(set, m_PlanarSurfaceLayouts[form]);
			if (!created)
			{
				// The frame shows no plane: nothing older than it, and highlights whole.
				m_PlanarSurfaces.Counts.x = 0;
				commandList->writeBuffer(m_PlanarSurfaceBuffer, &m_PlanarSurfaces, sizeof(m_PlanarSurfaces.Counts));
				commandList->clearTextureFloat(m_PlanarSurfaceTexture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
				if (m_TemporalFrame)
					commandList->clearTextureUInt(m_PlanarMotionTexture, nvrhi::AllSubresources, glm::packHalf2x16(glm::vec2(RenderData::c_NoReflectedMotion)));
				return false;
			}
			m_PlanarSurfaceSet = std::move(created);
			m_PlanarSetBound = textures;
			m_PlanarSetMaterialViews = materialViews;
		}
		for (uint32_t plane = 0; plane < count; plane++)
			BlurPlanarPicture(commandList, plane);
		nvrhi::ComputeState state;
		state.pipeline = m_PlanarSurfacePipelines[form];
		state.bindings = { m_PlanarSurfaceSet };
		commandList->setComputeState(state);
		commandList->dispatch((m_ViewportSize.x + c_GroupSize - 1) / c_GroupSize, (m_ViewportSize.y + c_GroupSize - 1) / c_GroupSize, 1);
		return true;
	}

	bool SceneRenderer::MergeScreenReflections(nvrhi::ICommandList* commandList)
	{
		if (!m_PlanarMergeSet || m_PlanarMergeBound != m_ScreenReflectionTexture)
		{
			nvrhi::BindingSetDesc set;
			set.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
				nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(27, m_PlanarSurfaceBuffer),
				nvrhi::BindingSetItem::Texture_SRV(28, m_ScreenReflectionTexture),
				nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
				nvrhi::BindingSetItem::Texture_UAV(0, m_PlanarSurfaceTexture)
			};
			nvrhi::BindingSetHandle created = m_Device->createBindingSet(set, m_PlanarMergeLayout);
			if (!created)
				return false;
			m_PlanarMergeSet = std::move(created);
			m_PlanarMergeBound = m_ScreenReflectionTexture;
		}
		nvrhi::ComputePipelineHandle& pipeline = m_PlanarMergePipelines[m_TracedReflectionFrame ? 1 : 0];
		if (!pipeline)
			pipeline = Renderer::GetPipelines().GetComputePipeline(GetPlanarMergeDesc(m_TracedReflectionFrame));
		if (!pipeline)
			return false;
		nvrhi::ComputeState state;
		state.pipeline = pipeline;
		state.bindings = { m_PlanarMergeSet };
		commandList->setComputeState(state);
		commandList->dispatch((m_ViewportSize.x + c_GroupSize - 1) / c_GroupSize, (m_ViewportSize.y + c_GroupSize - 1) / c_GroupSize, 1);
		return true;
	}

	nvrhi::IBindingSet* SceneRenderer::GetPlanarTemporalSet(uint32_t index)
	{
		if (!m_PlanarTemporalSets[index])
		{
			nvrhi::BindingSetDesc set = *m_TemporalResolveSets[index]->getDesc();
			set.addItem(nvrhi::BindingSetItem::Texture_SRV(27, m_PlanarSurfaceTexture));
			set.addItem(nvrhi::BindingSetItem::Texture_SRV(28, m_PlanarMotionTexture));
			set.addItem(nvrhi::BindingSetItem::Texture_SRV(29, m_SurfaceTexture));
			m_PlanarTemporalSets[index] = m_Device->createBindingSet(set, m_PlanarTemporalLayout);
			if (!m_PlanarTemporalSets[index])
				m_Errors.Report("failed to create the binding set of the anti-aliasing that follows planar reflections; they blur in motion");
		}
		return m_PlanarTemporalSets[index];
	}

	void SceneRenderer::ReleasePlanarSurfaces(std::vector<nvrhi::ResourceHandle>& released)
	{
		auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		release(m_PlanarSurfaceTexture);
		release(m_PlanarMotionTexture);
		release(m_PlanarSurfaceSet);
		release(m_PlanarMergeSet);
		for (nvrhi::BindingSetHandle& set : m_PlanarTemporalSets)
			release(set);
		for (PlanarView& view : m_PlanarViews)
		{
			for (nvrhi::BindingSetHandle& set : view.LevelSets)
				release(set);
			view.LevelSets.clear();
		}
		m_PlanarSetBound = {};
		m_PlanarMergeBound = nullptr;
		m_PlanarSurfaceForms = SurfaceForms::None;
		// The surface target goes with the last that reads it.
		if (!m_ScreenReflectionTexture)
			ReleaseScreenReflections(released);
	}

}
