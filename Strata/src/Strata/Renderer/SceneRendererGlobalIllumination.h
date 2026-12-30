#pragma once

#include "Strata/Renderer/BufferReadback.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/VoxelClipmap.h"

#include <nvrhi/nvrhi.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// A scene renderer's global illumination (SceneRendererGlobalIllumination.cpp): what SceneRenderer keeps of it, made by the first
// frame that wants it and released whole by the first that does not.
namespace Strata
{

	class PipelineRequests;

	struct SceneRenderer::GlobalIlluminationResources
	{
		GlobalIlluminationLayout Layout;
		Scope<VoxelClipmap> Clipmap;
		VoxelFrame Frame;                            // The latest frame's voxelization
		// The latest frame that built its voxelization (Prepare) recorded it: a frame that did not (it failed after its
		// extraction) makes the next start the clipmap over.
		bool Recorded = true;
		bool UnvoxelizedLogged = false;              // GIUnvoxelizedSubmeshes was logged (once while the resources live)
		RenderData::GlobalIlluminationConstants Constants = {};
		// Per voxel level: the material (albedo and occupancy), emission, normal and radiance textures, 3D, toroidal.
		struct Level
		{
			nvrhi::TextureHandle Material;
			nvrhi::TextureHandle Emission;
			nvrhi::TextureHandle Normal;
			nvrhi::TextureHandle Radiance;
			// RGBA16_UINT (the bytes of two words, PackCellTexel): each voxel's c_GICellsPerAxis^3 sub-voxel cells, a bit each (Include/Voxelize.slang); one texel unless the
			// layout keeps them (GlobalIlluminationLayout::Cells)
			nvrhi::TextureHandle Cells;
		};
		std::vector<Level> Levels;
		bool Cleared = false;                        // The textures were cleared (their first frame)
		nvrhi::BufferHandle ConstantBuffer;          // RenderData::GlobalIlluminationConstants (b1)
		nvrhi::BufferHandle Scratch;                 // A batch's eight words per voxel
		nvrhi::BufferHandle Tiles;                   // The large triangles' tiles of a batch
		nvrhi::BufferHandle TileArguments;           // VoxelTiles' dispatch arguments
		nvrhi::BufferHandle Counters;                // Tiles made, tile list overflows, dead probes, unused, surface voxels (c_GICounterWords)
		nvrhi::BufferHandle Regions;                 // The frame's VoxelRegion records
		nvrhi::BufferHandle Items;                   // VoxelWorkItem
		nvrhi::BufferHandle Groups;                  // VoxelBatch
		nvrhi::BufferHandle Materials;               // GIMaterial per material slot
		uint32_t MaterialCapacity = 0;
		nvrhi::SamplerHandle RepeatSampler;
		// The voxelizer: one layout for its passes but the tiles', which has no dispatch arguments (it reads them indirectly), and
		// a binding set of each per level (the level's textures), made again when the buffers they name change.
		nvrhi::BindingLayoutHandle VoxelLayout;
		nvrhi::BindingLayoutHandle TilesLayout;
		nvrhi::ComputePipelineHandle TrianglesPipeline;
		nvrhi::ComputePipelineHandle TilesPipeline;
		nvrhi::ComputePipelineHandle FillPipeline;
		nvrhi::ComputePipelineHandle FinalizePipeline;
		std::vector<nvrhi::BindingSetHandle> VoxelSets;
		std::vector<nvrhi::BindingSetHandle> TilesSets;
		const RenderSceneGPU* BoundScene = nullptr;
		uint64_t BoundSceneBuffers = 0;
		uint64_t BoundPoolBuffers = 0;
		uint64_t BoundPoolTables = 0;
		const nvrhi::IBuffer* BoundMaterials = nullptr;
		// The dynamic layer of moving objects (GI/VoxelMovers.comp): the frame's boxes, its bricks after those it puts back, and
		// what the bricks written held; a binding set per level. ComposedBricks: the bricks the levels' textures hold the layer
		// in now, put back before anything else is voxelized.
		nvrhi::BufferHandle MoverBoxes;              // RenderData::VoxelMover
		nvrhi::BufferHandle MoverBricks;             // RenderData::VoxelMoverBrick: twice the layout's bricks
		nvrhi::BufferHandle MoverBackup;             // c_GIMoverBackupWords per voxel of a brick, and c_GIMoverCellBackupWords more with the cells
		// Where something moves, for the field's history (RenderData::GIHistoryRegion): the bounds of the movers that moved or
		// stopped c_GIHistoryMoverRestFrames frames ago or less, and where they were the frame before; MoverBounds keeps the
		// frame's movers' boxes in world space and the frames each has stood where it is (0: it moved since the frame before).
		struct MoverBox
		{
			glm::dvec3 Minimum { 0.0 };
			glm::dvec3 Maximum { 0.0 };
			uint32_t StillFrames = 0;
		};
		nvrhi::BufferHandle HistoryRegions;
		std::vector<RenderData::GIHistoryRegion> HistoryRegionData;
		std::vector<MoverBox> MoverBounds;
		std::vector<MoverBox> PreviousMoverBounds; // The frame before's (kept: no allocation per frame)
		// Movers that ended their rest (their voxels fade over to the static layer, whose light differs from the movers'
		// layer's) while fades run and c_GIHistoryMoverRestFrames frames after: StillFrames counts the frames without a fade.
		std::vector<MoverBox> HandedOverBounds;
		// What else changes the light rays meet (rays only: the voxels hold neither): the skinned meshes that changed their pose or
		// their place c_GIHistoryMoverRestFrames frames ago or less, and the reach of the lights that changed.
		struct RayCharacter
		{
			uint32_t Proxy = 0;
			uint64_t PaletteVersion = 0;
			glm::mat4 Transform { 1.0f }; // The palette is relative to it: a character moved in its pose keeps its version
			MoverBox Box;
		};
		std::vector<RayCharacter> Characters;
		std::vector<RayCharacter> PreviousCharacters;
		// Where those that moved or went were: for the frame after a step, for c_GIHistoryMoverRestFrames more after a leap or once
		// one is gone (Box.StillFrames counts them), for no region of theirs holds the place any more.
		std::vector<RayCharacter> LeftCharacters;
		// A light that changed, once however often it does (FollowGlobalIlluminationRayLight): its reach now and before it moved
		// or went, and its color as the probes' histories hold it.
		struct RayLamp
		{
			uint32_t Record = 0;
			MoverBox Box;             // StillFrames: since the light last changed
			MoverBox Left;            // Its reach before it moved or went, while LeftHolds
			bool LeftHolds = false;
			uint32_t FollowFrames = 0; // The frames the histories in its reach are still as short as beside a mover
			glm::vec3 Held { 0.0f };
			float HistoryFrames = 0.0f; // This frame's: what the histories in its reach keep at most; 0: as long as any
			bool Done = false;
			bool Moved = false;     // Followed for more than its color: it moved, turned, came or went
			uint32_t Steps = 0;     // How often it was followed for its color alone while it is remembered
			bool Recolored = false; // Its color changed by enough to be followed, and it has not stood still since
			GlobalIllumination::LampFlicker Flicker;
		};
		std::vector<RayLamp> Lamps;       // By ascending record
		std::vector<RenderData::LightRecord> LampRecords; // As of LampVersion
		std::vector<uint32_t> LampChanges;                // Scratch
		uint64_t LampScene = 0;                           // RenderScene::GetId of the records (0: none)
		uint64_t LampVersion = 0;
		bool RaysChanged = false;                         // A light, a character or what the hits read changed since the frame before
		bool LampsRecolored = false;                      // Lamps changed their color alone since the frame before
		bool LampsFlicker = false;                        // Lamps keep changing their color, and every one of them flickers
		bool RaysWaited = false;                          // The latest traced frame's meshes, materials or textures were not all there
		nvrhi::BindingLayoutHandle MoverLayout;
		nvrhi::ComputePipelineHandle MoverPipeline;
		std::vector<nvrhi::BindingSetHandle> MoverSets;
		std::vector<RenderData::VoxelMoverBrick> ComposedBricks;
		std::optional<std::chrono::steady_clock::time_point> LastMoverTime; // The movers' clock (StepSeconds)
		// The light: per cascade its probes' validity, weights (but the top) and rays; the field; the passes' pipelines (their
		// layouts follow their binding sets: SceneRendererGlobalIlluminationPasses.cpp) and binding sets, made again when a level's or cascade's texture, the environment
		// cube or the counters change (Bound*).
		struct Cascade
		{
			nvrhi::TextureHandle Validity;
			nvrhi::TextureHandle Origins; // RGBA8, as Validity: where cascade 0's rays start (ProbeOriginRays.comp; null for the others and without rays)
			nvrhi::TextureHandle WeightsA;
			nvrhi::TextureHandle WeightsB;
			nvrhi::TextureHandle Atlas;
		};
		std::vector<Cascade> Cascades;
		nvrhi::TextureHandle PreviousValidity; // RGBA8: cascade 0's validity of the frame before, for the light of the rays' hits (null without them)
		nvrhi::TextureHandle Field;
		nvrhi::TextureHandle FieldDepth; // R32_UINT, two halves: each cascade-0 probe's tile of depth moments (FieldReduce.comp)
		nvrhi::TextureHandle FieldIrradiance; // RGBA16F: each cascade-0 probe's irradiance as nine harmonics (what scene passes read)
		nvrhi::TextureHandle FieldHistory;    // RGBA16F: each cascade-0 probe's history state, c_GIHistoryStateTexels texels (FieldReduce.comp)
		nvrhi::TextureHandle FrameField;      // RGBA16F: the latest frame's faces alone, laid out as Field (what re-injection reads; a texel where the layout does not bounce)
		nvrhi::TextureHandle FieldMean;       // RGBA32F: the history's first running mean of the faces, laid out as Field
		nvrhi::TextureHandle FieldIrradianceMean; // RGBA32F: the history's first running mean of the harmonics, laid out as FieldIrradiance
		nvrhi::TextureHandle FieldBound; // R32F: each cascade-0 probe's bound for the never-black floor, a texel at its storage probe (FieldReduce.comp)
		// The near probes (GlobalIlluminationLayout::NearProbes; none when the layout has none): per near cascade its validity,
		// weights over its parents and rays (but the finest's, which go straight into its field), and what FieldReduce keeps of
		// cascade 0's probes, laid out alike for the finest near cascade, but the frame's faces (Unused, a texel, is bound in their
		// place). NearRender is RenderCount + 1 of the latest frame that recorded their light (their history may go on from it),
		// NearHistoryProbe the world index of the near minimum their history's grid had.
		struct NearProbeTextures
		{
			std::vector<Cascade> Cascades;
			nvrhi::TextureHandle Field;
			nvrhi::TextureHandle Depth;
			nvrhi::TextureHandle Irradiance;
			nvrhi::TextureHandle History;
			nvrhi::TextureHandle FieldMean;
			nvrhi::TextureHandle IrradianceMean;
			nvrhi::TextureHandle Unused;
		};
		NearProbeTextures Near;
		uint64_t NearRender = 0;
		glm::i64vec3 NearHistoryProbe { 0 };
		bool NearFrame = false; // This frame updates the near probes (the layout has them: Ultra)
		// The field's history (Docs/DeveloperGuide.md, "Global illumination": History). The field's textures are toroidal: probe
		// i of the grid lives at texel (i + FieldTexel) mod the grid, FieldTexel the field minimum's world probe index mod the grid.
		// HistoryFrames counts the frames accumulated since the history started again (0: the next frame starts it), the frame's
		// rotation is GetFrameRotation(Turn) (Turn counts the frames since the history started again but those whose light jumped
		// right after a jump: SettleGlobalIllumination), LightJumped whether the latest frame's light jumped, and HistoryProbe is the
		// world probe index of the minimum the history's grid had.
		uint32_t HistoryFrames = 0;
		uint32_t Turn = 0;
		bool LightJumped = false;
		glm::i64vec3 HistoryProbe { 0 };
		// Multi-bounce by re-injection: VoxelInject reads the field the frame before left (its texture and cascade 0's validity
		// still hold it when injection runs) through these constants (b3), relative to that frame's camera.
		nvrhi::BufferHandle PreviousFieldBuffer;   // RenderData::GIFieldConstants
		RenderData::GIFieldConstants PreviousField = {};
		RenderData::GIFieldConstants LastField = {}; // The latest frame's field constants (Prepare), for the frame after it
		glm::dvec3 LastCamera { 0.0 };               // ...and its camera
		uint64_t FieldRender = 0;                    // RenderCount + 1 of the latest frame whose light passes were recorded whole
		// Settling: the light's inputs besides the voxels (the sun, the sky, the field's place), and the frames since they, the
		// voxels or the re-injection's source last changed.
		struct LightInputs
		{
			GlobalIllumination::LightInputs Light;
			glm::dvec3 FieldMinimum { 0.0 };

			bool operator==(const LightInputs&) const = default;
		};
		LightInputs SettleInputs;
		// The field's history in the frame's constants (FieldReduce.comp): whether it goes on and by how many probes the field
		// moved since the frame before, and the longest history (c_GIHistoryFrames).
		void SetFieldHistory(bool goesOn, const glm::i64vec3& shift);
		// The frame's rotation of the directions (GetFrameRotation of the turn: the identity on a history's first frame) and cascade
		// 0's faces' cosine sums under it.
		void SetFieldTurn(uint32_t turn);
		glm::dvec3 FieldMinimum { 0.0 };             // This frame's field minimum corner (world)
		uint32_t StableFrames = 0;
		uint32_t StableInputFrames = 0;           // Frames since the light last changed (voxel work, materials, movers, the sun, the sky; not the field's place)
		// Frames since the history started again or the light last jumped (GlobalIllumination::LightJumped): while the bounces
		// build up after either (GetSettleFrames), the history is at most c_GIHistoryJumpFrames long.
		uint32_t ClimbFrames = 0;
		// As StableFrames and StableInputFrames, but for lamps that change their color alone: what the light settles by while every
		// such lamp flickers (GlobalIllumination::LampFlicker).
		uint32_t StableFramesBesideLamps = 0;
		uint32_t StableInputFramesBesideLamps = 0;
		// The atmosphere the frame before's environment was computed from, and how many others came before it
		// (GlobalIllumination::LightInputs::Atmosphere).
		std::optional<AtmosphereSettings> LitAtmosphere;
		uint32_t LitAtmosphereNumber = 0;
		uint32_t SteadyObjectFrames = 0; // Since a mover, a material, a character or a lamp last changed (c_GIHistorySteadyFrames)
		glm::vec4 SolidAngleNorms { 0.0f };        // RenderData::GlobalIlluminationConstants::SolidAngleNorms
		struct Pass
		{
			nvrhi::BindingLayoutHandle Layout;
			nvrhi::ComputePipelineHandle Pipeline;
			std::vector<nvrhi::BindingSetHandle> Sets; // Per level (inject) or per cascade
			bool Traces = false;                       // Its pipeline has the scene's, the textures' and the ray tracing scene's sets first
		};
		Pass Inject;
		Pass Downsample;
		Pass Validity;
		Pass Weights;
		Pass March;
		Pass Reduce;
		// The near cascades' passes: the variants of the field's compiled for them (ST_GI_NEAR_PASS, Include/GIProbes.slang), a set
		// per near cascade (the march's from the second on, the reduce's the finest's alone).
		Pass NearValidity;
		Pass NearWeights;
		Pass NearMarch;
		Pass NearReduce;
		// The rays against the scene's triangles (GlobalIlluminationLayout::Rays; GI/CascadeRays.comp), a set per cascade, and the reduces
		// that add up what they brought.
		Pass Trace;
		Pass TracedReduce;
		Pass NearTrace;
		Pass TracedWeights;
		Pass NearTracedWeights;
		Pass NearTracedReduce;
		// The passes' binding sets in the order of their Sets, made of the textures and buffers there are (null ones where the resources
		// only describe a layout: DescribeOnly). `traces` as Pass::Traces.
		using SetVisitor = std::function<void(Pass GlobalIlluminationResources::* pass, const nvrhi::BindingSetDesc& set, const char* shader, bool traces)>;
		void VisitLightSets(nvrhi::IBuffer* frameConstants, nvrhi::ISampler* linearClamp, nvrhi::ITexture* environment, const SetVisitor& visit) const;
		void VisitRaySets(const SetVisitor& visit) const;
		// The voxelizer's and the light's binding layouts, made here, and their pipelines, asked for; false when a layout could not be
		// made. The rays' own: `sceneLayouts` are the scene's, the bindless textures' and the ray tracing scene's.
		bool AddPipelines(PipelineRequests& pipelines, nvrhi::IBuffer* frameConstants, nvrhi::ISampler* linearClamp);
		bool AddRayPipelines(PipelineRequests& pipelines, const nvrhi::BindingLayoutVector& sceneLayouts);
		// What the two need to know of a layout, without making a texture: for pipelines that are only prepared.
		void DescribeOnly(const GlobalIlluminationLayout& layout);
		std::array<Pass*, 10> GetLightPasses()
		{
			return { &Inject, &Downsample, &Validity, &Weights, &March, &Reduce, &NearValidity, &NearWeights, &NearMarch, &NearReduce };
		}
		Pass TracedOrigins; // Where cascade 0's rays start (GI/ProbeOriginRays.comp)
		std::array<Pass*, 7> GetRayPasses()
		{
			return { &Trace, &TracedReduce, &NearTrace, &NearTracedReduce, &TracedWeights, &NearTracedWeights, &TracedOrigins };
		}
		bool RaysBound = false;                      // The rays' pipelines and binding sets were made
		bool RaysFailed = false;                     // They could not be (reported once): the march stands in
		uint32_t RaysPause = 0;                      // The frames until they are tried again
		bool PlannedRays = false;                    // This frame's rays are traced if its ray tracing scene comes about (Prepare)
		bool RayFrame = false;                       // The latest frame that recorded its light traced them
		bool VoxelsShown = false;                    // The voxels view shows this frame: they are lit also where rays are traced
		const nvrhi::ITexture* BoundEnvironment = nullptr;
		bool LightBound = false;
		bool LightCleared = false;                   // The light's textures were cleared (their first frame)
		// The voxels view.
		nvrhi::BindingLayoutHandle ViewLayout;
		nvrhi::GraphicsPipelineHandle ViewPipeline;
		nvrhi::BindingSetHandle ViewSet;
		// The probes view.
		nvrhi::BindingLayoutHandle ProbeViewLayout;
		nvrhi::GraphicsPipelineHandle ProbeViewPipeline;
		nvrhi::BindingSetHandle ProbeViewSet;
		// The counters' copies, each with the frame it copied (RenderCount + 1).
		struct CounterReadback
		{
			Scope<BufferReadback> Readback;
			uint64_t Render = 0;
		};
		std::array<CounterReadback, 3> Readbacks;
		uint32_t ReadbackIndex = 0;
		bool ReadbackRecorded = false;
		uint64_t MemoryBytes = 0;
	};

}
