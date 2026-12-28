#include "stpch.h"
#include "Strata/VFX/ParticleRenderer.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Assert.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Core/Log.h"
#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/BindlessTextureTable.h"
#include "Strata/Renderer/BufferReadback.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Scene/Scene.h"
#include "Strata/VFX/ParticleSimulation.h"
#include "Strata/VFX/ParticleSort.h"
#include "Strata/VFX/ParticleWorld.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Strata
{

	namespace
	{

		IParticleSimulation* s_Simulation = nullptr;

		// Include/ParticleDraw.slang's ParticleViewEmitter flags.
		constexpr uint32_t c_EmitterDrawn = 1u << 0;
		constexpr uint32_t c_EmitterNoTexture = 1u << 1;
		constexpr uint32_t c_EmitterNormalMap = 1u << 2;
		constexpr uint32_t c_EmitterGrayscale = 1u << 3;
		constexpr uint32_t c_EmitterPuff = 1u << 4;

		// VFX/Compact.comp's group, its arguments' layout and push constants.
		constexpr uint32_t c_CompactGroup = 256;
		constexpr uint32_t c_LightGroup = 64;
		constexpr uint32_t c_ArgumentCount = 12;          // 0-3 the draw, 4-6 the lighting's groups, 7 survivors, 8 alive
		constexpr uint32_t c_LightArgumentsOffset = 4 * sizeof(uint32_t);
		constexpr uint32_t c_DrawnIndex = 1;
		constexpr uint32_t c_AliveIndex = 8;
		constexpr uint32_t c_LightingBytes = 64;          // Include/ParticleDraw.slang's ParticleLighting
		// Versions of the view's constants: one write per frame, frames in flight and a few views of one renderer at most.
		constexpr uint32_t c_ViewConstantVersions = 16;
		// Set 2's registers (Include/ParticleDraw.slang, VFX/Particle.slang, VFX/ParticleLight.comp). NVRHI's validation compares
		// register numbers across a pipeline's layouts whatever their space, so they lie past the scene set's (b0, b3, t0-t65).
		constexpr uint32_t c_ViewConstantsRegister = 4;
		constexpr uint32_t c_ViewTablesRegister = 70; // t70-t77: the pool's tables and the view's
		constexpr uint32_t c_ViewTableCount = 8;
		constexpr uint32_t c_DepthRegister = 78;
		constexpr uint32_t c_ItemsRegister = 79;
		constexpr uint32_t c_SortedItemsRegister = 80;
		constexpr uint32_t c_LightingRegister = 81;
		constexpr uint32_t c_ArgumentsRegister = 82;
		constexpr uint32_t c_GradientsRegister = 83; // The pool's color rows (a table of the view's, past the passes' own)
		constexpr uint32_t c_ExposureRegister = 84;  // The renderer's exposure (SceneEffectFrame::ExposureBuffer), for the draw

		struct CompactParameters
		{
			uint32_t GroupCount = 0;
			uint32_t ItemCapacity = 0;
			uint32_t LightGroupSize = c_LightGroup;
			uint32_t Padding = 0;
		};

		FrameStageID GetSimulateStage()
		{
			static const FrameStageID s_Stage = FrameProfiler::Get().RegisterStage("GPU.EffectsSimulate", false, FrameStageKind::GPU);
			return s_Stage;
		}

		FrameStageID GetEffectsStage()
		{
			static const FrameStageID s_Stage = FrameProfiler::Get().RegisterStage("GPU.Effects", false, FrameStageKind::GPU);
			return s_Stage;
		}

		FrameStageID GetEffectsDrawStage()
		{
			static const FrameStageID s_Stage = FrameProfiler::Get().RegisterStage("GPU.EffectsDraw", false, FrameStageKind::GPU);
			return s_Stage;
		}

		nvrhi::BufferHandle CreateStructuredBuffer(nvrhi::IDevice* device, uint64_t elements, uint32_t stride, const std::string& name, bool uav,
			bool indirect = false)
		{
			return device->createBuffer(nvrhi::BufferDesc()
				.setByteSize(std::max<uint64_t>(elements, 1) * stride)
				.setStructStride(stride)
				.setCanHaveUAVs(uav)
				.setIsDrawIndirectArgs(indirect)
				.setInitialState(uav ? nvrhi::ResourceStates::UnorderedAccess : nvrhi::ResourceStates::ShaderResource)
				.setKeepInitialState(true)
				.setDebugName(name));
		}

		uint32_t CeilPowerOfTwo(uint32_t value)
		{
			uint32_t result = 1;
			while (result < value && result < (1u << 31))
				result <<= 1;
			return result;
		}

		// The lighting views particles appear in: the lit image and its luminance. The others show surfaces' values or one kind
		// of light, which particles have none of.
		bool IsDrawnInLightingView(SceneLightingView view)
		{
			return view == SceneLightingView::None || view == SceneLightingView::Luminance;
		}

	}

	void RegisterParticleRenderer()
	{
		// Registered with the module, after the renderer's stages (their perf log columns exist before a log writes its header).
		GetSimulateStage();
		GetEffectsStage();
		GetEffectsDrawStage();
		const bool registered = SceneEffectRegistry::Register("VFX.Particles", [](const SceneEffectPassContext& context) -> Scope<ISceneEffectPass>
		{
			return CreateScope<ParticleRenderer>(context);
		});
		ST_CORE_VERIFY(registered, "The VFX module could not register its particle renderer");
	}

	void ParticleRenderer::SetSimulation(IParticleSimulation* simulation)
	{
		s_Simulation = simulation;
	}

	ParticleRenderer::ParticleRenderer(const SceneEffectPassContext& context)
		: m_DebugName(context.DebugName + ".Particles")
		, m_Device(context.Device)
	{
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		// Space 2 of the view's passes (Include/ParticleDraw.slang): the view's constants and the pool's tables, then each
		// pass's own.
		auto viewItems = []()
		{
			// Bound as set 2 by its place in the pipelines' layouts.
			nvrhi::BindingLayoutDesc desc;
			desc.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(c_ViewConstantsRegister) };
			for (uint32_t slot = 0; slot < c_ViewTableCount; slot++)
				desc.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_ViewTablesRegister + slot));
			desc.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_GradientsRegister));
			return desc;
		};
		nvrhi::BindingLayoutDesc compactLayout = viewItems();
		compactLayout.visibility = nvrhi::ShaderType::Compute;
		for (uint32_t slot = 0; slot < 5; slot++)
			compactLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(slot));
		compactLayout.bindings.push_back(nvrhi::BindingLayoutItem::PushConstants(1, sizeof(CompactParameters)));
		m_CompactLayout = Renderer::GetPipelines().GetBindingLayout(compactLayout);
		nvrhi::BindingLayoutDesc lightLayout = viewItems();
		lightLayout.visibility = nvrhi::ShaderType::Compute;
		lightLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_ItemsRegister));
		lightLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_ArgumentsRegister));
		lightLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(5));
		m_LightLayout = Renderer::GetPipelines().GetBindingLayout(lightLayout);
		nvrhi::BindingLayoutDesc drawLayout = viewItems();
		drawLayout.visibility = nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel;
		drawLayout.bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(c_DepthRegister));
		drawLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_ItemsRegister));
		drawLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_SortedItemsRegister));
		drawLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_LightingRegister));
		drawLayout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(c_ExposureRegister));
		m_DrawLayout = Renderer::GetPipelines().GetBindingLayout(drawLayout);

		m_VertexShader = shaders.Get("VFX/Particle.vert");
		m_PixelShader = shaders.Get("VFX/Particle.frag");
		m_ViewConstantBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(ViewConstants))
			.setIsConstantBuffer(true)
			.setIsVolatile(true)
			.setMaxVersions(c_ViewConstantVersions)
			.setDebugName(m_DebugName + ".View"));
		m_Arguments = CreateStructuredBuffer(m_Device, c_ArgumentCount, sizeof(uint32_t), m_DebugName + ".Arguments", true, true);
		// Bound in place of the renderer's exposure in frames without one; the draw then never reads it (ViewConstants::Screen.z).
		m_NoExposure = CreateStructuredBuffer(m_Device, 4, sizeof(float), m_DebugName + ".NoExposure", false);
		// The sort's pipelines and the readbacks are made by the first frame that draws particles (EnsureViewBuffers): renderers
		// of scenes without effects (thumbnails, previews, probe bakes) never make them.
		m_Valid = m_CompactLayout && m_LightLayout && m_DrawLayout && m_VertexShader && m_PixelShader && m_ViewConstantBuffer && m_Arguments
			&& m_NoExposure;
		if (!m_Valid)
			ST_CORE_ERROR("{}: the particle renderer's resources could not be created; particles are not drawn", m_DebugName);
	}

	ParticleRenderer::~ParticleRenderer() = default;

	const ParticleGPU::ParticleSceneBuffers* ParticleRenderer::SimulateOnGPU(nvrhi::ICommandList* commandList, uint32_t& outSimulatedSteps)
	{
		outSimulatedSteps = 0;
		if (!m_SceneGPU)
			m_SceneGPU = ParticleSceneGPU::Acquire(m_Device, *m_World);
		if (!m_SceneGPU)
			return nullptr;
		// Every renderer of the world asks; only the first of a frame finds steps the GPU has not simulated.
		if (m_SceneGPU->Simulate(commandList, *m_World))
		{
			const ParticleSimulation::FramePlan& plan = m_SceneGPU->GetLastPlan();
			outSimulatedSteps = static_cast<uint32_t>(std::min<uint64_t>(plan.Steps.size() + plan.MissedSteps, std::numeric_limits<uint32_t>::max()));
		}
		m_SceneBuffers = m_SceneGPU->GetBuffers();
		return m_SceneBuffers.PoolCapacity > 0 ? &m_SceneBuffers : nullptr;
	}

	const ParticleRenderer::ResolvedTexture* ParticleRenderer::ResolveTexture(AssetHandle handle, float pixelSize, float cells)
	{
		for (ResolvedTexture& texture : m_Textures)
		{
			if (texture.Handle == handle)
			{
				texture.PixelSize = std::max(texture.PixelSize, pixelSize);
				texture.Cells = std::max(texture.Cells, cells);
				return &texture;
			}
		}
		ResolvedTexture resolved;
		resolved.Handle = handle;
		resolved.PixelSize = pixelSize;
		resolved.Cells = cells;
		AssetManagerBase* assets = m_Frame.EffectScene->GetAssetManager();
		// Requested once per frame at High priority (what burns and smokes in view is what players look at).
		const Ref<Texture> texture = assets ? assets->GetAsset<Texture>(handle, AssetPriority::High) : nullptr;
		if (texture && texture->GetBindlessSlot() != BindlessTextureTable::c_InvalidSlot)
		{
			resolved.State = TextureState::Ready;
			// The bindless table holds far fewer than 2^24 textures: the slot fits the vertex output's 24 bits it shares with
			// nothing, and the mask only keeps a corrupt slot inside the table.
			resolved.Slot = texture->GetBindlessSlot() & 0xFFFFFFu;
			resolved.Grayscale = texture->GetSpecification().Grayscale;
			resolved.Size = std::max(texture->GetWidth(), texture->GetHeight());
			resolved.MipCount = texture->GetMipCount();
		}
		else if (!assets || !assets->IsHandleValid(handle) || assets->GetAssetState(handle) == AssetState::Failed)
		{
			// Missing (deleted) or failed to load: drawn as the soft dot, said once per renderer.
			resolved.State = TextureState::Unusable;
			if (std::find(m_ReportedTextures.begin(), m_ReportedTextures.end(), handle) == m_ReportedTextures.end())
			{
				m_ReportedTextures.push_back(handle);
				ST_CORE_WARN("{}: the effect texture {} is missing or failed to load; its particles are drawn as soft dots", m_DebugName, static_cast<uint64_t>(handle));
			}
		}
		else
		{
			// Loading, or loaded and waiting for its bindless slot.
			m_Stats.PendingAssets++;
		}
		m_Textures.push_back(resolved);
		return &m_Textures.back();
	}

	bool ParticleRenderer::Prepare(const SceneEffectFrame& frame)
	{
		ST_PROFILE_FUNCTION();
		m_Prepared = false;
		m_Drawing = false;
		m_Stats = {};
		PollReadbacks();
		// A mirrored view may first see an effect long after the view it belongs to did: its pipeline is compiled on a worker
		// from its first frame on, not in the frame that draws with it.
		if (m_Valid && frame.ClipPlane && frame.TranslucentFramebuffer && frame.SceneBindingLayout && !m_ClippedPipelineAsked)
		{
			m_ClippedPipelineAsked = true;
			if (const std::optional<nvrhi::GraphicsPipelineDesc> desc = DescribeDrawPipeline(frame.SceneBindingLayout, frame.BindlessLayout, true))
				Renderer::GetPipelines().PrepareGraphicsPipeline(*desc, frame.TranslucentFramebuffer->getFramebufferInfo());
		}
		if (!m_Valid || !frame.EffectScene)
		{
			m_SceneGPU = nullptr;
			return false;
		}
		ParticleWorld* world = ParticleWorld::Find(*frame.EffectScene);
		if (!world || (m_SceneGPU && m_SceneGPU->GetWorldID() != world->GetID()))
			m_SceneGPU = nullptr;
		if (!world || world->GetInstanceCount() == 0)
		{
			m_SceneGPU = nullptr;
			return false;
		}
		world->RequestDensity(frame.DeviceFrame, frame.EffectsDensity);
		const ParticleStepRecord* record = world->FindStep(world->GetLatestStep());
		if (!record || record->Instances.empty())
			return false;
		m_Frame = frame;
		m_World = world;
		// From here on the frame has particles: RecordCompute keeps the simulation up with the world even when this view draws
		// none of them (all out of view or culled, or a lighting view without particles), so that effects never pause while
		// nobody looks at them.
		m_Prepared = true;
		m_Stats.Instances = static_cast<uint32_t>(record->Instances.size());
		if (!IsDrawnInLightingView(frame.LightingView))
			return true;

		// The view's frustum in camera-relative space (rows of the unjittered view-projection; reversed-Z: near is w - z),
		// normalized once so that each instance's test is a dot product.
		const glm::mat4& matrix = frame.UnjitteredViewProjection;
		auto row = [&matrix](int index) { return glm::vec4(matrix[0][index], matrix[1][index], matrix[2][index], matrix[3][index]); };
		std::array<glm::vec4, 5> planes = { row(3) + row(0), row(3) - row(0), row(3) + row(1), row(3) - row(1), row(3) - row(2) };
		for (glm::vec4& plane : planes)
		{
			const float length = glm::length(glm::vec3(plane));
			plane = length > 0.0f ? plane / length : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		}
		// A view that starts at a plane sees nothing behind it (as Frustum::ReplaceNearPlane).
		if (frame.ClipPlane)
			planes.back() = *frame.ClipPlane;
		const float projectionScale = std::abs(frame.Projection[1][1]) * 0.5f * static_cast<float>(frame.ViewportSize.y);

		// The instances: origins and drawn poses relative to the camera (subtracted in double), drawn when their bounds are in
		// view and within their cull distance.
		uint32_t slots = 0;
		for (const ParticleGPU::GPUInstance& instance : record->Instances)
			slots = std::max(slots, instance.Index + 1);
		m_ViewInstances.assign(slots, ViewInstance {});
		m_InstanceDrawn.assign(slots, 0);
		m_PixelSizes.assign(slots, 0.0f);
		const glm::dvec3 camera = glm::dvec3(frame.CameraPosition);
		for (const ParticleGPU::GPUInstance& instance : record->Instances)
		{
			ParticleCullBounds bounds;
			if (!world->GetCullBounds(instance.Index, bounds))
				continue;
			const glm::vec3 center = glm::vec3(glm::dvec3(bounds.Center) - camera);
			const float distance = frame.Orthographic ? std::abs(glm::dot(center, frame.CameraForward)) : glm::length(center);
			if (bounds.CullDistance > 0.0f && distance - bounds.Radius > bounds.CullDistance)
				continue;
			bool inside = true;
			for (const glm::vec4& plane : planes)
			{
				if (glm::dot(glm::vec3(plane), center) + plane.w < -bounds.Radius)
				{
					inside = false;
					break;
				}
			}
			if (!inside)
				continue;
			ParticlePose pose;
			if (!world->GetDrawnPose(instance.Index, frame.StepAlpha, pose))
				continue;
			ViewInstance& view = m_ViewInstances[instance.Index];
			view.Origin = glm::vec4(glm::vec3(glm::dvec3(instance.Origin) - camera), 0.0f);
			view.Position = glm::vec4(glm::vec3(glm::dvec3(pose.Position) - camera), 0.0f);
			view.Rotation = glm::vec4(pose.Rotation.x, pose.Rotation.y, pose.Rotation.z, pose.Rotation.w);
			view.Scale = glm::vec4(pose.Scale, 0.0f);
			m_InstanceDrawn[instance.Index] = 1;
			m_Stats.DrawnInstances++;
			const float depth = frame.Orthographic ? 1.0f : std::max(distance, frame.Near);
			m_PixelSizes[instance.Index] = std::min(2.0f * bounds.Radius * projectionScale / depth, static_cast<float>(frame.ViewportSize.y));
		}
		if (m_Stats.DrawnInstances == 0)
			return true;

		// The emitters of drawn instances, with their textures (an emitter whose texture is not in yet is not drawn).
		const std::vector<ParticleGPU::GPUEmitter>& emitters = world->GetEmitters();
		const std::vector<ParticleGPU::GPUEmitterParams>& params = world->GetParams();
		const std::vector<ParticleParamsTextures>& textures = world->GetParamTextures();
		m_ViewEmitters.assign(emitters.size(), ViewEmitter {});
		m_Textures.clear();
		bool anyDrawn = false;
		for (size_t index = 0; index < emitters.size(); index++)
		{
			const ParticleGPU::GPUEmitter& emitter = emitters[index];
			if ((emitter.Flags & ParticleGPU::c_EmitterActive) == 0 || emitter.Instance >= slots || !m_InstanceDrawn[emitter.Instance]
				|| emitter.Params >= params.size())
				continue;
			const ParticleGPU::GPUEmitterParams& emitterParams = params[emitter.Params];
			const ParticleParamsTextures handles = emitter.Params < textures.size() ? textures[emitter.Params] : ParticleParamsTextures {};
			const float cells = (emitterParams.ModuleFlags & ParticleGPU::c_ModuleFlipbook) != 0
				? static_cast<float>(std::max({ emitterParams.Flipbook.Columns, emitterParams.Flipbook.Rows, 1u })) : 1.0f;
			ViewEmitter& view = m_ViewEmitters[index];
			// Without a texture (none, or one that will not load): the Shape, a dot or a puff.
			const uint32_t untextured = c_EmitterDrawn | c_EmitterNoTexture | ((emitterParams.Renderer.Flags & ParticleGPU::c_RendererPuff) != 0 ? c_EmitterPuff : 0u);
			if (static_cast<uint64_t>(handles.Texture) == 0)
			{
				view.Flags = untextured;
			}
			else
			{
				const ResolvedTexture* texture = ResolveTexture(handles.Texture, m_PixelSizes[emitter.Instance], cells);
				if (texture->State == TextureState::Pending)
					continue;
				if (texture->State == TextureState::Unusable)
					view.Flags = untextured;
				else
				{
					view.Flags = c_EmitterDrawn | (texture->Grayscale ? c_EmitterGrayscale : 0u);
					view.Texture = texture->Slot;
				}
			}
			if (emitterParams.Renderer.Lighting == static_cast<uint32_t>(ParticleGPU::LightingMode::Lit) && static_cast<uint64_t>(handles.NormalMap) != 0)
			{
				// Lit with the sphere's normal until the normal map is in.
				const ResolvedTexture* normalMap = ResolveTexture(handles.NormalMap, m_PixelSizes[emitter.Instance], cells);
				if (normalMap->State == TextureState::Ready)
				{
					view.Flags |= c_EmitterNormalMap;
					view.NormalMap = normalMap->Slot;
				}
			}
			anyDrawn = true;
		}
		if (!anyDrawn)
			return true;

		// Mip streaming: each drawn texture at the largest size it covers. A flipbook's frame (1 / cells of the texture across)
		// spans the whole quad, so a unit of its coordinates spans the quad's pixels times the cells, at a tiling of 1.
		if (frame.VisibleTextures)
		{
			for (const ResolvedTexture& resolved : m_Textures)
			{
				if (resolved.State == TextureState::Ready)
					frame.VisibleTextures->push_back(VisibleTextureUse { resolved.Handle, resolved.Size, resolved.MipCount, resolved.PixelSize, 1.0f,
						resolved.PixelSize * resolved.Cells });
			}
		}

		// The view's tables (the constants follow in RecordCompute, once the simulation's counts are known).
		const uint64_t instanceBytes = m_ViewInstances.size() * sizeof(ViewInstance);
		const uint64_t emitterBytes = m_ViewEmitters.size() * sizeof(ViewEmitter);
		if (!m_ViewInstanceBuffer || m_ViewInstanceBuffer->getDesc().byteSize < instanceBytes)
			m_ViewInstanceBuffer = CreateStructuredBuffer(m_Device, CeilPowerOfTwo(static_cast<uint32_t>(m_ViewInstances.size())), sizeof(ViewInstance),
				m_DebugName + ".ViewInstances", false);
		if (!m_ViewEmitterBuffer || m_ViewEmitterBuffer->getDesc().byteSize < emitterBytes)
			m_ViewEmitterBuffer = CreateStructuredBuffer(m_Device, CeilPowerOfTwo(static_cast<uint32_t>(m_ViewEmitters.size())), sizeof(ViewEmitter),
				m_DebugName + ".ViewEmitters", false);
		if (!m_ViewInstanceBuffer || !m_ViewEmitterBuffer)
			return false;
		frame.CommandList->writeBuffer(m_ViewInstanceBuffer, m_ViewInstances.data(), instanceBytes);
		frame.CommandList->writeBuffer(m_ViewEmitterBuffer, m_ViewEmitters.data(), emitterBytes);
		m_Stats.UploadedBytes += instanceBytes + emitterBytes + sizeof(ViewConstants);
		m_Drawing = true;
		return true;
	}

	bool ParticleRenderer::EnsureViewBuffers(uint32_t poolCapacity)
	{
		if (!m_Sort)
		{
			m_Sort = CreateScope<ParticleSort>(m_Device, m_DebugName);
			for (size_t index = 0; index < m_Readbacks.size(); index++)
				m_Readbacks[index] = CreateScope<BufferReadback>(m_Device, c_ArgumentCount * sizeof(uint32_t), m_DebugName + ".Counts");
		}
		if (!m_Sort->IsValid())
			return false;
		const uint32_t items = std::min(CeilPowerOfTwo(std::max(poolCapacity, 1u)), c_MaxDrawnParticles);
		if (poolCapacity > m_PoolCapacity || !m_GroupCounts)
		{
			const uint32_t pool = CeilPowerOfTwo(std::max(poolCapacity, c_CompactGroup));
			m_GroupCounts = CreateStructuredBuffer(m_Device, pool / c_CompactGroup, sizeof(uint32_t), m_DebugName + ".GroupCounts", true);
			m_PoolCapacity = m_GroupCounts ? pool : 0;
		}
		if (items > m_ItemCapacity || !m_Keys)
		{
			m_Keys = CreateStructuredBuffer(m_Device, items, sizeof(uint32_t), m_DebugName + ".Keys", true);
			m_Payloads = CreateStructuredBuffer(m_Device, items, sizeof(uint32_t), m_DebugName + ".Payloads", true);
			m_Items = CreateStructuredBuffer(m_Device, items, sizeof(uint32_t), m_DebugName + ".Items", true);
			m_Lighting = CreateStructuredBuffer(m_Device, items, c_LightingBytes, m_DebugName + ".Lighting", true);
			m_ItemCapacity = m_Keys && m_Payloads && m_Items && m_Lighting ? items : 0;
		}
		if (m_PoolCapacity == 0 || m_ItemCapacity == 0)
		{
			ST_CORE_ERROR("{}: the particle renderer's buffers for {} particles could not be created", m_DebugName, poolCapacity);
			m_Keys = nullptr;
			m_GroupCounts = nullptr;
			return false;
		}
		return true;
	}

	bool ParticleRenderer::EnsureBindingSets(const ParticleGPU::ParticleSceneBuffers& buffers)
	{
		BindingKey key;
		key.Buffers = { buffers.Particles, buffers.Emitters, buffers.Params, buffers.Instances, buffers.Curves, buffers.Parameters, buffers.Gradients,
			m_ViewInstanceBuffer.Get(), m_ViewEmitterBuffer.Get(), m_GroupCounts.Get(), m_Arguments.Get(), m_Keys.Get(), m_Payloads.Get(), m_Items.Get(), m_Lighting.Get() };
		key.Depth = m_Frame.DepthTexture;
		key.Scene = m_Frame.SceneBindingSet;
		key.Exposure = m_Frame.ExposureBuffer ? m_Frame.ExposureBuffer : m_NoExposure.Get();
		if (key == m_BindingKey && m_CompactSet && m_LightSet && m_DrawSet && m_SceneLayout == m_Frame.SceneBindingLayout && m_ViewPipelinesCreated)
			return true;
		auto viewItems = [&]()
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(c_ViewConstantsRegister, m_ViewConstantBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 0, buffers.Particles),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 1, buffers.Emitters),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 2, buffers.Params),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 3, buffers.Instances),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 4, m_ViewInstanceBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 5, m_ViewEmitterBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 6, buffers.Curves),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ViewTablesRegister + 7, buffers.Parameters),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(c_GradientsRegister, buffers.Gradients)
			};
			return desc;
		};
		nvrhi::BindingSetDesc compact = viewItems();
		compact.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_GroupCounts));
		compact.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_Arguments));
		compact.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, m_Keys));
		compact.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, m_Payloads));
		compact.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_UAV(4, m_Items));
		compact.bindings.push_back(nvrhi::BindingSetItem::PushConstants(1, sizeof(CompactParameters)));
		nvrhi::BindingSetDesc light = viewItems();
		light.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ItemsRegister, m_Items));
		light.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ArgumentsRegister, m_Arguments));
		light.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_UAV(5, m_Lighting));
		nvrhi::BindingSetDesc draw = viewItems();
		draw.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(c_DepthRegister, m_Frame.DepthTexture));
		draw.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ItemsRegister, m_Items));
		draw.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(c_SortedItemsRegister, m_Payloads));
		draw.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(c_LightingRegister, m_Lighting));
		draw.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(c_ExposureRegister, key.Exposure));
		m_CompactSet = m_Device->createBindingSet(compact, m_CompactLayout);
		m_LightSet = m_Device->createBindingSet(light, m_LightLayout);
		m_DrawSet = m_Device->createBindingSet(draw, m_DrawLayout);
		m_BindingKey = key;
		if (!m_CompactSet || !m_LightSet || !m_DrawSet)
		{
			m_BindingKey = {};
			return false;
		}

		// The pipelines take the renderer's scene layout (space 0) and the bindless table's (space 1) before the view's.
		if (m_SceneLayout != m_Frame.SceneBindingLayout || !m_ViewPipelinesCreated)
		{
			m_SceneLayout = m_Frame.SceneBindingLayout;
			PipelineRequests requests;
			m_ViewPipelinesCreated = AddViewPipelines(requests, m_SceneLayout, m_Frame.BindlessLayout, m_ViewPipelines) && requests.Create(Renderer::GetPipelines());
			m_DrawPipeline = nullptr;
		}
		return m_ViewPipelinesCreated;
	}

	bool ParticleRenderer::AddViewPipelines(PipelineRequests& requests, nvrhi::IBindingLayout* sceneLayout, nvrhi::IBindingLayout* bindlessLayout,
		ViewPipelines& outPipelines) const
	{
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		bool complete = true;
		const auto add = [&](const char* name, nvrhi::IBindingLayout* layout, nvrhi::ComputePipelineHandle& outPipeline)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = shaders.Get(name);
			desc.bindingLayouts = { sceneLayout, bindlessLayout, layout };
			if (desc.CS)
				requests.Add(desc, outPipeline);
			else
				complete = false;
		};
		add("VFX/CompactCount.comp", m_CompactLayout, outPipelines.Count);
		add("VFX/CompactScan.comp", m_CompactLayout, outPipelines.Scan);
		add("VFX/Compact.comp", m_CompactLayout, outPipelines.Write);
		add("VFX/ParticleLight.comp", m_LightLayout, outPipelines.Light);
		return complete;
	}

	void ParticleRenderer::AddPipelines(const SceneEffectPipelineContext& context, PipelineRequests& pipelines)
	{
		ST_CORE_ASSERT(pipelines.GetPurpose() == PipelineRequests::Purpose::Prepare, "Only prepared: the handles go with this call");
		// Where there is any effect, not only where the scene's entities play one: scripts play them anywhere, and the first
		// explosion of a level is the worst frame to compile ten pipelines in.
		const AssetManagerBase* assets = context.EffectScene ? context.EffectScene->GetAssetManager() : nullptr;
		if (!m_Valid || !assets || !assets->HasAssetOfType(AssetType::ParticleSystem))
			return;
		ParticleSimulation::Kernels::AddPipelines(pipelines);
		ParticleSort::AddPipelines(pipelines);
		ViewPipelines unused; // The first frame with particles asks for its own, and reports what is missing
		static_cast<void>(AddViewPipelines(pipelines, context.SceneBindingLayout, context.BindlessLayout, unused));
		if (const std::optional<nvrhi::GraphicsPipelineDesc> draw = DescribeDrawPipeline(context.SceneBindingLayout, context.BindlessLayout, false))
			pipelines.Add(*draw, context.Framebuffer);
	}

	void ParticleRenderer::RecordCompute(nvrhi::ICommandList* commandList)
	{
		ST_PROFILE_FUNCTION();
		const bool drawing = m_Drawing;
		m_Drawing = false;
		if (!m_Prepared)
			return;
		if (m_Frame.GPUTimer)
			m_Frame.GPUTimer->Next(GetSimulateStage());
		uint32_t simulatedSteps = 0;
		const ParticleGPU::ParticleSceneBuffers* buffers = s_Simulation
			? s_Simulation->Simulate(*m_Frame.EffectScene, *m_World, m_Frame.DeviceFrame, commandList, simulatedSteps)
			: SimulateOnGPU(commandList, simulatedSteps);
		m_Stats.SimulatedSteps += simulatedSteps;
		// Frames whose effects are all out of view only simulate: GPU.Effects is timed in frames that compact, sort and light.
		if (!drawing || !buffers || buffers->PoolCapacity == 0 || !buffers->Particles || !buffers->Emitters || !buffers->Params || !buffers->Instances
			|| !buffers->Curves || !buffers->Parameters || !buffers->Gradients)
			return;
		if (m_Frame.GPUTimer)
			m_Frame.GPUTimer->Next(GetEffectsStage());
		if (!EnsureViewBuffers(buffers->PoolCapacity) || !EnsureBindingSets(*buffers))
			return;

		ViewConstants constants;
		constants.Timing = glm::vec4(m_Frame.StepAlpha, c_DefaultStretchSeconds, 0.0f, 0.0f);
		const float nearPlane = std::max(m_Frame.Near, 1e-4f);
		const float farPlane = std::max(m_Frame.Far, nearPlane * 1.001f);
		constants.DepthRange = glm::vec4(nearPlane, farPlane, m_Frame.Orthographic ? 1.0f / (farPlane - nearPlane) : 1.0f / std::log2(farPlane / nearPlane),
			m_Frame.Orthographic ? 1.0f : 0.0f);
		constants.Counts = glm::uvec4(buffers->PoolCapacity, std::min<uint32_t>(buffers->EmitterCount, static_cast<uint32_t>(m_ViewEmitters.size())),
			std::min<uint32_t>(buffers->InstanceCount, static_cast<uint32_t>(m_ViewInstances.size())), 0u);
		// Emission rolls off against the frame's exposure only where the image is tone mapped by it: not in HDR images (bakes,
		// captures) or the lighting views, whose values are not exposed.
		const bool rollOff = m_Frame.ExposureBuffer && m_Frame.LightingView == SceneLightingView::None;
		constants.Screen = glm::vec4(static_cast<float>(m_Frame.ViewportSize.y), std::abs(m_Frame.Projection[1][1]), rollOff ? 1.0f : 0.0f, 0.0f);
		commandList->writeBuffer(m_ViewConstantBuffer, &constants, sizeof(constants));

		CompactParameters parameters;
		parameters.GroupCount = (buffers->PoolCapacity + c_CompactGroup - 1) / c_CompactGroup;
		parameters.ItemCapacity = m_ItemCapacity;
		nvrhi::BindingSetVector bindings = { m_Frame.SceneBindingSet, m_Frame.BindlessTable, m_CompactSet };
		auto barrier = [&]()
		{
			// The compaction's passes read each other's writes through one binding set: NVRHI places no barrier there.
			for (nvrhi::IBuffer* buffer : { m_GroupCounts.Get(), m_Arguments.Get(), m_Keys.Get(), m_Payloads.Get(), m_Items.Get() })
				commandList->setBufferState(buffer, nvrhi::ResourceStates::UnorderedAccess);
			commandList->commitBarriers();
		};
		commandList->clearBufferUInt(m_Arguments, 0);
		barrier();
		auto dispatch = [&](nvrhi::IComputePipeline* pipeline, uint32_t groups)
		{
			nvrhi::ComputeState state;
			state.pipeline = pipeline;
			state.bindings = bindings;
			commandList->setComputeState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch(groups);
			barrier();
		};
		dispatch(m_ViewPipelines.Count, parameters.GroupCount);
		dispatch(m_ViewPipelines.Scan, 1);
		dispatch(m_ViewPipelines.Write, parameters.GroupCount);

		// Far first, stably: equal keys keep the slot order.
		if (!m_Sort->Record(commandList, m_Keys, m_Payloads, m_ItemCapacity, m_Arguments, c_DrawnIndex))
			return;

		nvrhi::ComputeState lightState;
		lightState.pipeline = m_ViewPipelines.Light;
		lightState.bindings = { m_Frame.SceneBindingSet, m_Frame.BindlessTable, m_LightSet };
		lightState.indirectParams = m_Arguments;
		commandList->setComputeState(lightState);
		commandList->dispatchIndirect(c_LightArgumentsOffset);

		// The counts for the statistics, read back a few frames later.
		for (size_t index = 0; index < m_Readbacks.size(); index++)
		{
			if (m_Readbacks[index]->IsValid() && m_ReadbackStates[index] == ReadbackState::Free)
			{
				m_Readbacks[index]->Record(commandList, m_Arguments, 0, c_ArgumentCount * sizeof(uint32_t));
				m_ReadbackStates[index] = ReadbackState::Recorded;
				break;
			}
		}
		m_Drawing = true;
	}

	nvrhi::IGraphicsPipeline* ParticleRenderer::GetDrawPipeline(nvrhi::IFramebuffer* framebuffer)
	{
		const nvrhi::FramebufferInfo& info = framebuffer->getFramebufferInfo();
		const bool clipped = m_Frame.ClipPlane.has_value();
		if (m_DrawPipeline && m_DrawPipelineInfo == info && m_DrawPipelineClipped == clipped)
			return m_DrawPipeline;
		const std::optional<nvrhi::GraphicsPipelineDesc> desc = DescribeDrawPipeline(m_Frame.SceneBindingLayout, m_Frame.BindlessLayout, clipped);
		if (!desc)
			return nullptr;
		m_DrawPipeline = Renderer::GetPipelines().GetGraphicsPipeline(*desc, info);
		m_DrawPipelineInfo = info;
		m_DrawPipelineClipped = clipped;
		return m_DrawPipeline;
	}

	std::optional<nvrhi::GraphicsPipelineDesc> ParticleRenderer::DescribeDrawPipeline(nvrhi::IBindingLayout* sceneLayout, nvrhi::IBindingLayout* bindlessLayout, bool clipped)
	{
		if (clipped && !m_ClippedVertexShader)
			m_ClippedVertexShader = Renderer::GetShaderLibrary().Get("VFX/ParticleClipped.vert");
		if (clipped && !m_ClippedVertexShader)
			return std::nullopt; // Logged; particles would show from behind the plane
		// Premultiplied: (color * a, a * (1 - blend)) over ONE, ONE_MINUS_SRC_ALPHA. The target's alpha takes the transmittance
		// through what covers it, as the blended submeshes leave it (temporal anti-aliasing reads it as coverage).
		nvrhi::BlendState::RenderTarget blend;
		blend.setBlendEnable(true)
			.setSrcBlend(nvrhi::BlendFactor::One)
			.setDestBlend(nvrhi::BlendFactor::InvSrcAlpha)
			.setSrcBlendAlpha(nvrhi::BlendFactor::Zero)
			.setDestBlendAlpha(nvrhi::BlendFactor::InvSrcAlpha);
		// The reactive mask (SceneEffectFrame::TranslucentFramebuffer's second target) keeps the largest value drawn.
		nvrhi::BlendState::RenderTarget reactive;
		reactive.setBlendEnable(true)
			.setSrcBlend(nvrhi::BlendFactor::One)
			.setDestBlend(nvrhi::BlendFactor::One)
			.setBlendOp(nvrhi::BlendOp::Max)
			.setSrcBlendAlpha(nvrhi::BlendFactor::One)
			.setDestBlendAlpha(nvrhi::BlendFactor::One)
			.setBlendOpAlpha(nvrhi::BlendOp::Max)
			.setColorWriteMask(nvrhi::ColorMask::Red);
		nvrhi::GraphicsPipelineDesc desc;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.VS = clipped ? m_ClippedVertexShader : m_VertexShader;
		desc.PS = m_PixelShader;
		desc.bindingLayouts = { sceneLayout, bindlessLayout, m_DrawLayout };
		desc.renderState.rasterState.setCullNone();
		desc.renderState.blendState.setRenderTarget(0, blend);
		desc.renderState.blendState.setRenderTarget(1, reactive);
		desc.renderState.depthStencilState.setDepthTestEnable(true).setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		return desc;
	}

	void ParticleRenderer::DrawTranslucent(nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer)
	{
		ST_PROFILE_FUNCTION();
		if (!m_Drawing || !framebuffer)
			return;
		nvrhi::IGraphicsPipeline* pipeline = GetDrawPipeline(framebuffer);
		if (!pipeline)
			return;
		if (m_Frame.GPUTimer)
			m_Frame.GPUTimer->Next(GetEffectsDrawStage());
		nvrhi::GraphicsState state;
		state.pipeline = pipeline;
		state.framebuffer = framebuffer;
		state.viewport.addViewportAndScissorRect(framebuffer->getFramebufferInfo().getViewport());
		state.bindings = { m_Frame.SceneBindingSet, m_Frame.BindlessTable, m_DrawSet };
		state.indirectParams = m_Arguments;
		commandList->setGraphicsState(state);
		commandList->drawIndirect(0, 1);
	}

	void ParticleRenderer::PollReadbacks()
	{
		for (size_t index = 0; index < m_Readbacks.size(); index++)
		{
			if (!m_Readbacks[index])
				continue;
			BufferReadback& readback = *m_Readbacks[index];
			if (m_ReadbackStates[index] == ReadbackState::Recorded)
			{
				// Recorded in an earlier frame of this renderer, whose command list has executed since.
				readback.Submit();
				m_ReadbackStates[index] = ReadbackState::Submitted;
			}
			else if (m_ReadbackStates[index] == ReadbackState::Submitted && readback.IsReady())
			{
				std::array<uint32_t, c_ArgumentCount> counts {};
				if (readback.Read(counts.data(), sizeof(counts)))
				{
					m_DrawnParticles = counts[c_DrawnIndex];
					m_AliveParticles = counts[c_AliveIndex];
				}
				m_ReadbackStates[index] = ReadbackState::Free;
			}
		}
	}

	void ParticleRenderer::ContributeStats(SceneEffectStats& stats)
	{
		SceneEffectStats frame = m_Stats;
		if (m_Drawing)
		{
			frame.AliveParticles = m_AliveParticles;
			frame.DrawnParticles = m_DrawnParticles;
			frame.CulledParticles = m_AliveParticles > m_DrawnParticles ? m_AliveParticles - m_DrawnParticles : 0;
		}
		stats += frame;
	}

}
