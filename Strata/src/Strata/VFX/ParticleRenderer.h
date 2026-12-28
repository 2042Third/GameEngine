#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Renderer/SceneEffect.h"
#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class BufferReadback;
	class ParticleSort;
	class ParticleWorld;
	class Scene;

	// Where a scene's particles live on the GPU (ParticleGPU::ParticleSceneBuffers): a simulation brings a scene's pool to its
	// world's latest step and lends its buffers to the renderers that draw the scene. Renderers simulate through
	// ParticleSceneGPU unless one is set (ParticleRenderer::SetSimulation): the renderer's tests lend a pool they filled.
	// Main thread.
	class IParticleSimulation
	{
	public:
		virtual ~IParticleSimulation() = default;

		// Records into `commandList` what brings `scene`'s particles to `world`'s latest step (nothing when another renderer
		// of `deviceFrame` already did) and returns the scene's buffers, valid until the frame's draws are recorded; null when
		// the scene has none (yet). `outSimulatedSteps`: the steps this call simulated.
		virtual const ParticleGPU::ParticleSceneBuffers* Simulate(Scene& scene, const ParticleWorld& world, uint64_t deviceFrame, nvrhi::ICommandList* commandList,
			uint32_t& outSimulatedSteps) = 0;
	};

	// The particle renderer, an effect pass of every SceneRenderer (registered by RegisterVFXModule; DeveloperGuide, "Particle
	// rendering"). Per view, in GPU.EffectsSimulate: the world's GPU simulation brought to its latest step (the first view of
	// a frame does the work). In GPU.Effects: the drawn instances' particles compacted in slot order (frustum, screen size, the
	// instance's cull distance and textures), keyed by depth under their emitter's sort bias, sorted stably on the GPU
	// (ParticleSort), lit and fogged per particle (VFX/ParticleLight.comp). In GPU.EffectsDraw: one indirect draw of every
	// drawn particle of the view, far first, premultiplied into the HDR target after the blended submeshes. Scenes without
	// instances cost a check; the scene's particles are simulated through the world's ParticleSceneGPU, shared by the world's
	// renderers (or the simulation SetSimulation set), and nothing is drawn in the lighting views that replace the image's
	// light.
	class ParticleRenderer final : public ISceneEffectPass
	{
	public:
		// The most particles a view draws: survivors past it (in slot order) are not drawn.
		static constexpr uint32_t c_MaxDrawnParticles = 1u << 18;
		// Stretched quads' seconds per speed where the emitter says 0 (a 180-degree shutter at 24 frames a second).
		static constexpr float c_DefaultStretchSeconds = 1.0f / 48.0f;

		explicit ParticleRenderer(const SceneEffectPassContext& context);
		~ParticleRenderer() override;

		ParticleRenderer(const ParticleRenderer&) = delete;
		ParticleRenderer& operator=(const ParticleRenderer&) = delete;

		bool Prepare(const SceneEffectFrame& frame) override;
		void RecordCompute(nvrhi::ICommandList* commandList) override;
		void DrawTranslucent(nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer) override;
		void ContributeStats(SceneEffectStats& stats) override;
		void AddPipelines(const SceneEffectPipelineContext& context, PipelineRequests& pipelines) override;

		// A simulation every renderer draws from instead of the GPU simulation (null: ParticleSceneGPU again). The caller keeps it
		// alive while set (tests).
		static void SetSimulation(IParticleSimulation* simulation);

	private:
		// What the view's shaders read of an instance and an emitter (Include/ParticleDraw.slang's mirrors).
		struct ViewConstants
		{
			glm::vec4 Timing = glm::vec4(0.0f);
			glm::vec4 DepthRange = glm::vec4(0.0f);
			glm::uvec4 Counts = glm::uvec4(0u);
			glm::vec4 Screen = glm::vec4(0.0f);
		};
		struct ViewInstance
		{
			glm::vec4 Origin = glm::vec4(0.0f);   // xyz: GPUInstance::Origin minus the camera
			glm::vec4 Position = glm::vec4(0.0f); // xyz: the drawn position minus the camera
			glm::vec4 Rotation = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			glm::vec4 Scale = glm::vec4(1.0f);
		};
		struct ViewEmitter
		{
			uint32_t Flags = 0;
			uint32_t Texture = 0;
			uint32_t NormalMap = 0;
			uint32_t Padding = 0;
		};
		enum class TextureState : uint8_t
		{
			Pending = 0, // Loading or waiting for its bindless slot: its emitters wait (counted pending)
			Ready,
			Unusable     // Missing or failed: its emitters draw the soft dot
		};
		// A texture's state this frame, resolved once per frame however many emitters use it.
		struct ResolvedTexture
		{
			AssetHandle Handle = UUID::Null();
			TextureState State = TextureState::Pending;
			uint32_t Slot = 0;
			bool Grayscale = false;
			uint32_t Size = 0;      // Its larger side in texels (Ready)
			uint32_t MipCount = 0;
			float PixelSize = 0.0f; // The largest on-screen size of what draws it (viewport-height pixels)
			float Cells = 1.0f;     // Its flipbook's cells across (a frame's texels span the quad)
		};
		// The binding sets made from a set of buffers; made again when any changes.
		struct BindingKey
		{
			std::array<nvrhi::IBuffer*, 15> Buffers {};
			nvrhi::ITexture* Depth = nullptr;
			nvrhi::IBindingSet* Scene = nullptr;
			nvrhi::IBuffer* Exposure = nullptr;
			bool operator==(const BindingKey&) const = default;
		};

		const ResolvedTexture* ResolveTexture(AssetHandle handle, float pixelSize, float cells);
		bool EnsureViewBuffers(uint32_t poolCapacity);
		bool EnsureBindingSets(const ParticleGPU::ParticleSceneBuffers& buffers);
		nvrhi::IGraphicsPipeline* GetDrawPipeline(nvrhi::IFramebuffer* framebuffer);
		std::optional<nvrhi::GraphicsPipelineDesc> DescribeDrawPipeline(nvrhi::IBindingLayout* sceneLayout, nvrhi::IBindingLayout* bindlessLayout, bool clipped);
		// The view's compute passes, which take the renderer's scene layout.
		struct ViewPipelines
		{
			nvrhi::ComputePipelineHandle Count;
			nvrhi::ComputePipelineHandle Scan;
			nvrhi::ComputePipelineHandle Write;
			nvrhi::ComputePipelineHandle Light;
		};
		// False where a shader is missing.
		bool AddViewPipelines(PipelineRequests& requests, nvrhi::IBindingLayout* sceneLayout, nvrhi::IBindingLayout* bindlessLayout, ViewPipelines& outPipelines) const;
		void PollReadbacks();
		// Brings the world's ParticleSceneGPU to its latest step (the first renderer of a frame does the work) and returns its
		// buffers; null while it holds no particles.
		const ParticleGPU::ParticleSceneBuffers* SimulateOnGPU(nvrhi::ICommandList* commandList, uint32_t& outSimulatedSteps);

	private:
		std::string m_DebugName;
		nvrhi::IDevice* m_Device = nullptr;
		bool m_Valid = false;

		nvrhi::BindingLayoutHandle m_CompactLayout;
		nvrhi::BindingLayoutHandle m_LightLayout;
		nvrhi::BindingLayoutHandle m_DrawLayout;
		nvrhi::IBindingLayout* m_SceneLayout = nullptr; // The renderer's (the pipelines were made with it)
		ViewPipelines m_ViewPipelines;
		bool m_ViewPipelinesCreated = false;
		nvrhi::ShaderHandle m_VertexShader;
		nvrhi::ShaderHandle m_ClippedVertexShader; // Made by the first frame with a clip plane: its device has clip distances
		nvrhi::ShaderHandle m_PixelShader;
		nvrhi::FramebufferInfo m_DrawPipelineInfo;
		nvrhi::GraphicsPipelineHandle m_DrawPipeline;
		bool m_DrawPipelineClipped = false;
		bool m_ClippedPipelineAsked = false; // Its compilation began with the first frame with a clip plane
		Scope<ParticleSort> m_Sort;

		// The view's buffers.
		nvrhi::BufferHandle m_ViewConstantBuffer;
		nvrhi::BufferHandle m_NoExposure;
		nvrhi::BufferHandle m_ViewInstanceBuffer; // A ViewInstance per instance slot
		nvrhi::BufferHandle m_ViewEmitterBuffer;
		nvrhi::BufferHandle m_GroupCounts;
		nvrhi::BufferHandle m_Arguments;          // Include/ParticleDraw.slang: the draw's, the lighting's, the counts
		nvrhi::BufferHandle m_Keys;
		nvrhi::BufferHandle m_Payloads;
		nvrhi::BufferHandle m_Items;
		nvrhi::BufferHandle m_Lighting;
		uint32_t m_PoolCapacity = 0;              // What m_GroupCounts covers
		uint32_t m_ItemCapacity = 0;              // Elements of the item lists
		BindingKey m_BindingKey;
		nvrhi::BindingSetHandle m_CompactSet;
		nvrhi::BindingSetHandle m_LightSet;
		nvrhi::BindingSetHandle m_DrawSet;

		// GPU counts read back (the compaction's arguments), a few frames late.
		enum class ReadbackState : uint8_t
		{
			Free = 0,
			Recorded, // Its copy is in a frame's command list, executed by the next frame
			Submitted // Waiting for the GPU
		};
		std::array<Scope<BufferReadback>, 3> m_Readbacks;
		std::array<ReadbackState, 3> m_ReadbackStates {};
		uint32_t m_AliveParticles = 0;
		uint32_t m_DrawnParticles = 0;

		// The GPU state of the world this renderer draws (shared with the world's other renderers; dropped when the scene has no
		// effects, so that a renderer holds no pool it does not draw).
		Ref<ParticleSceneGPU> m_SceneGPU;
		ParticleGPU::ParticleSceneBuffers m_SceneBuffers;

		// The frame between Prepare and DrawTranslucent.
		SceneEffectFrame m_Frame;
		ParticleWorld* m_World = nullptr;
		bool m_Prepared = false;
		bool m_Drawing = false;
		SceneEffectStats m_Stats;
		std::vector<ViewInstance> m_ViewInstances;
		std::vector<uint8_t> m_InstanceDrawn;
		std::vector<float> m_PixelSizes;          // Per instance slot: its bounds' on-screen size
		std::vector<AssetHandle> m_ReportedTextures; // Missing or failed textures already logged
		std::vector<ViewEmitter> m_ViewEmitters;
		std::vector<ResolvedTexture> m_Textures;
	};

	// Registers the particle renderer's GPU stages (GPU.EffectsSimulate, GPU.Effects, GPU.EffectsDraw) and its effect pass;
	// part of RegisterVFXModule.
	void RegisterParticleRenderer();

}
