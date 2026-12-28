#pragma once

#include "Strata/Core/Base.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class GPUPassTimer;
	class PipelineRequests;
	class Scene;
	struct VisibleTextureUse;
	enum class SceneLightingView : uint8_t;

	// What a renderer's effect passes did in a frame (SceneRendererStats::Effects), as the passes report it in
	// ISceneEffectPass::ContributeStats. Counts the GPU makes (particles alive, drawn) arrive frames later, as the passes
	// read them back.
	struct SceneEffectStats
	{
		uint32_t Instances = 0;         // Effect instances of the scene the passes looked at
		uint32_t DrawnInstances = 0;    // Of those, the ones drawn in the view
		uint32_t SimulatedSteps = 0;    // Fixed steps the frame simulated on the GPU (0 when another renderer did)
		uint32_t AliveParticles = 0;
		uint32_t DrawnParticles = 0;
		uint32_t CulledParticles = 0;
		uint32_t PendingAssets = 0;     // Effects and textures still loading (not drawn yet); counted in PendingAssets too
		uint64_t UploadedBytes = 0;     // Particle data, tables and constants uploaded this frame

		SceneEffectStats& operator+=(const SceneEffectStats& other);
		bool operator==(const SceneEffectStats&) const = default;
	};

	// A frame of a SceneRenderer as its effect passes see it, in Prepare: read-only, every field valid until the frame's
	// draws are recorded (DrawTranslucent returned). Positions are camera-relative as in every scene shader (DeveloperGuide,
	// "Camera-relative space"): the view matrices only rotate, so a pass uploads what it places relative to CameraPosition,
	// subtracting in double.
	struct SceneEffectFrame
	{
		Scene* EffectScene = nullptr;            // The rendered scene
		uint64_t DeviceFrame = 0;                // Renderer::GetFrameNumber(): renderers of one device frame share it
		glm::uvec2 ViewportSize = glm::uvec2(0); // Pixels

		// The camera. View has no translation; Projection and ViewProjection carry the frame's temporal jitter in frames with
		// temporal anti-aliasing (TemporalFrame), so what effects draw lines up with what the scene drew;
		// UnjitteredViewProjection is the camera's own (culling, screen sizes, and passes that draw the same pixels in every
		// frame, as particles do, so that TAA neither blurs nor shimmers them).
		glm::vec3 CameraPosition = glm::vec3(0.0f); // World position
		glm::vec3 CameraForward = glm::vec3(0.0f, 0.0f, -1.0f);
		float Near = 0.1f;                          // Meters
		float Far = 1000.0f;
		bool Orthographic = false;
		glm::mat4 View = glm::mat4(1.0f);
		glm::mat4 Projection = glm::mat4(1.0f);   // Reversed-Z, depth [0, 1]
		glm::mat4 ViewProjection = glm::mat4(1.0f);
		glm::mat4 UnjitteredViewProjection = glm::mat4(1.0f);
		bool TemporalFrame = false;               // Temporal anti-aliasing resolves this frame
		// The plane the view starts at (SceneRenderOptions::ClipPlane; FrameConstants::ClipPlane, which the shaders read), camera-
		// relative: passes draw nothing on its negative side (with clip distances, which the device then has).
		std::optional<glm::vec4> ClipPlane;

		// The HDR target's scale: what is written to it is luminance in nits times PreExposure (as every scene pass writes).
		float PreExposure = 1.0f;
		// The renderer's exposure as its latest post-processing left it (Include/Exposure.slang's buffer of
		// RenderData::c_ExposureValues floats; [ST_EXPOSURE_MULTIPLIER] is what the tone mapping multiplies luminance in nits
		// by, so 0.18 is middle gray): a frame behind, smooth as the adaptation. Shaders only read it. Null before the renderer
		// wrote one and in HDROutput frames, which are not tone mapped.
		nvrhi::IBuffer* ExposureBuffer = nullptr;
		// How far from the poses before the scene's latest stepping frame to those after it this frame draws (Scene::GetStepAlpha).
		float StepAlpha = 1.0f;
		// The forward pass joins global illumination's field this frame (the scene set's field is valid).
		bool GlobalIlluminationField = false;
		// The renderer's RendererQualitySettings::EffectsDensity: the share of their spawn rates effects spawn.
		float EffectsDensity = 1.0f;
		// The frame's options (SceneRenderOptions) a pass may draw differently for: an HDR image as the result (bakes and
		// captures: nothing is post-processed) and the lighting debug view (Lighting and Indirect shade without albedo,
		// the others replace the image). Probe captures (ProbeCapture) call no pass: effects are never baked into probes.
		bool HDROutput = false;
		SceneLightingView LightingView {};

		// The scene's binding layout and set (space 0 of every forward pipeline: the frame constants, lights, clusters,
		// cascades, local shadows, the environment and the GI field) and the bindless texture table (space 1). Visible to
		// every shader stage. Effects add no FrameConstants fields: they bind constant buffers of their own in other spaces.
		nvrhi::IBindingLayout* SceneBindingLayout = nullptr;
		nvrhi::IBindingSet* SceneBindingSet = nullptr;
		nvrhi::IBindingLayout* BindlessLayout = nullptr;
		nvrhi::IDescriptorTable* BindlessTable = nullptr;
		// The scene depth (reversed-Z: 1 near, 0 far), drawn by the prepass before RecordCompute. Sampled only: nothing an
		// effect does writes it.
		nvrhi::ITexture* DepthTexture = nullptr;
		// The HDR color target with the scene depth attached read-only, for DrawTranslucent: effects test against the depth,
		// never write it, and may sample it while drawing (soft particles). Its second attachment is the reactive mask (R8,
		// cleared to 0 in TemporalFrame frames): how much of each pixel temporal anti-aliasing shows from this frame alone
		// (1: the history is not read there). Passes write it with a maximum blend where what they add would be averaged away
		// (small, bright, moving light: sparks); pipelines are made for both targets, and a pass that marks nothing gives the
		// second a color write mask of none. Outside TemporalFrame frames nothing reads it.
		nvrhi::IFramebuffer* TranslucentFramebuffer = nullptr;

		nvrhi::ICommandList* CommandList = nullptr; // Open: Prepare records its uploads here
		// The renderer's GPU timer of the frame (GPUProfiler.h). A pass times its work as GPU stages of its own (registered
		// by its module): Next(its stage) before it. After each hook the renderer goes back to the stage it was in, so the
		// renderer's stages never count a pass's work.
		GPUPassTimer* GPUTimer = nullptr;
		// Textures drawn, appended with their on-screen sizes for mip streaming (SceneRenderer::GetVisibleTextures).
		std::vector<VisibleTextureUse>* VisibleTextures = nullptr;
	};

	// What a pass's pipelines are made from, before a frame (ISceneEffectPass::AddPipelines): as in SceneEffectFrame.
	struct SceneEffectPipelineContext
	{
		Scene* EffectScene = nullptr;
		nvrhi::FramebufferInfo Framebuffer; // SceneEffectFrame::TranslucentFramebuffer's formats
		nvrhi::IBindingLayout* SceneBindingLayout = nullptr;
		nvrhi::IBindingLayout* BindlessLayout = nullptr;
	};

	// A pass a module adds to every SceneRenderer inside its HDR frame: simulation and per-view work in compute after the
	// reflections (depth, light clusters, shadows and the GI field are ready), drawing after the blended submeshes of the
	// transparent pass, all before temporal anti-aliasing, bloom and tone mapping. The renderer knows nothing of the module:
	// modules register factories (SceneEffectRegistry) and each renderer makes one pass per factory when it is constructed.
	// A renderer calls RecordCompute and DrawTranslucent only in frames whose Prepare returned true, and calls ContributeStats
	// in every frame but probe captures (SceneRenderOptions::ProbeCapture), which call no pass. Main thread only.
	class ISceneEffectPass
	{
	public:
		virtual ~ISceneEffectPass() = default;

		// Culls, requests what it draws and uploads (frame.CommandList); false when it has nothing to do this frame (a scene
		// without effects costs as little as a check whether it has any).
		virtual bool Prepare(const SceneEffectFrame& frame) = 0;
		// Compute work of the frame (simulation, sorting, lighting), recorded after the Reflections stage.
		virtual void RecordCompute(nvrhi::ICommandList* commandList) = 0;
		// Draws into `framebuffer` (SceneEffectFrame::TranslucentFramebuffer) after the blended submeshes.
		virtual void DrawTranslucent(nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer) = 0;
		// Adds what the latest frame did to `stats` (called once per frame, after DrawTranslucent's place, also in frames
		// whose Prepare returned false).
		virtual void ContributeStats(SceneEffectStats& stats) = 0;
		// Asks for the pipelines the scene's effects will be simulated and drawn with, while the scene still loads
		// (SceneRenderer::PreparePipelines, whose requests are PipelineRequests::Purpose::Prepare): what is left out is compiled by
		// the first frame that needs it, which then shows late.
		virtual void AddPipelines(const SceneEffectPipelineContext& /*context*/, PipelineRequests& /*pipelines*/) {}
	};

	struct SceneEffectPassContext
	{
		std::string DebugName; // Of the SceneRenderer
		nvrhi::IDevice* Device = nullptr;
	};

	using SceneEffectFactory = std::function<Scope<ISceneEffectPass>(const SceneEffectPassContext& context)>;

	// The effect passes renderers make. Modules register their factories in their registration function (the composition
	// root runs them before any renderer exists); renderers made afterwards make one pass per factory, in registration order.
	// Main thread only.
	class SceneEffectRegistry
	{
	public:
		struct Entry
		{
			std::string Name;
			SceneEffectFactory Factory;
		};

		// Adds a factory, or replaces the one registered under the same name. False (nothing changes) for an empty name or
		// factory.
		static bool Register(std::string name, SceneEffectFactory factory);
		// Removes a factory (tests register passes of their own and remove them); renderers made before keep their passes.
		// False when no factory has the name.
		static bool Unregister(std::string_view name);
		static const std::vector<Entry>& GetAll();
	};

}
