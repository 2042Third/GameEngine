#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/RaySceneUsage.h"
#include "Strata/Renderer/RayTracingCharacters.h"
#include "Strata/Renderer/RayTracingData.h"
#include "Strata/Renderer/VertexSkinning.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class AssetManagerBase;
	class AssetResolveCache;
	class GPUPassTimer;
	class MeshAccelerationStructures;
	class PipelineRequests;
	class RenderScene;
	class RenderSceneGPU;
	struct ProxyVisibilityFilter;
	struct SceneCamera;
	struct VisibleTextureUse;

	// How far a frame's rays go and how much detail they meet.
	struct RaySceneSettings
	{
		float Reach = 200.0f;      // Meters from the camera beyond which proxies are left out (0: none are)
		float MinAngle = 0.0035f;  // Proxies whose bounding sphere is seen under a smaller radius (radians) are left out (0: none are)
		float LevelError = 0.01f;  // How far the level of detail rays meet may lie off a surface's full detail (meters)
		float TextureDetail = 0.5f; // The textures' levels hits need, as a share of what the view needs at the same distance

		// What serves two that trace the same frame: the farther, finer and sharper of each.
		static RaySceneSettings Merge(const RaySceneSettings& first, const RaySceneSettings& second);
	};

	struct RaySceneStats
	{
		uint32_t Meshes = 0;        // Meshes rays can meet: their structures are built
		uint32_t MeshesWaiting = 0; // Meshes in reach still to be looked at, still loading, or whose structures are still to be built
		uint32_t Proxies = 0;       // The top level's instances: one per proxy, those left out without a structure
		uint32_t Lights = 0;        // Records the light grid was built of
		uint32_t LightGrids = 0;    // Light grids built since the scene was made
		uint32_t MeshesChecked = 0; // Meshes the frame looked up, and materials (with their textures)
		uint32_t MaterialsChecked = 0;
		uint32_t MaterialsWaiting = 0; // Materials in reach still to be looked at, or still loading, themselves or a texture
		uint32_t TexturesWaiting = 0;  // The textures of materials looked up that are still loading, each once
		// Materials in reach by what rays do not follow yet: glass (transmissive and not all metal), alpha-blended ones, those with a
		// clear coat, those with an occlusion map.
		uint32_t GlassMaterials = 0;
		uint32_t BlendedMaterials = 0;
		uint32_t CoatedMaterials = 0;
		uint32_t OccludedMaterials = 0;
		uint32_t ProxiesRead = 0;   // Proxies the main thread read (RaySceneUsage)
		RayCharacterStats Characters; // The skinned meshes (RayTracingCharacters), not among Meshes
		// GPU memory of the top level, its instances, the records and the light grid. Not the memory the top level is built in, which
		// NVRHI keeps with the renderer's command list.
		uint64_t Bytes = 0;
	};

	// What building and binding the ray tracing scene takes that no scene decides: made once by whoever traces (a scene renderer's is
	// kept for its life), and shared by the RayTracingScenes it makes. Pipelines that trace are made with Layout and stay usable while
	// ray tracing scenes come and go; NVRHI accepts binding sets of this very layout only. Of the device's PipelineCache, so every
	// renderer that traces has the same.
	struct RayTracingPrograms
	{
		nvrhi::BindingLayoutHandle Layout; // Set 2 of a pipeline that traces (after the scene's and the bindless textures')
		nvrhi::BindingLayoutHandle InstanceLayout;
		nvrhi::ComputePipelineHandle InstancePipeline;
		nvrhi::BindingLayoutHandle LightGridLayout;
		nvrhi::ComputePipelineHandle LightGridPipeline;
		Ref<const VertexSkinning> Skinning;

		// Null when the device makes one of them not.
		static Ref<const RayTracingPrograms> Create();
		// Makes the layouts and asks for the pipelines: SceneRenderer::PreparePipelines asks for them ahead of the first frame that
		// traces.
		void AddPipelines(PipelineRequests& pipelines);
	};

	// The scene as rays meet it (Docs/DeveloperGuide.md, "Ray tracing"): one per scene renderer, made by the first frame that traces.
	// Every frame the GPU writes the top level's instances and a record per submesh from the render scene's GPU copy
	// (RenderSceneGPU), which follows the scene's change logs, and builds the top level anew, relative to the camera: the main
	// thread's work does not grow with the instances. It chooses, per mesh, the coarsest level of detail within LevelError at the
	// largest scale in reach and asks for its structure (MeshAccelerationStructures). Meshes and materials are looked up when they
	// change and while they load, at most c_MaxMeshLookups and c_MaxMaterialLookups a frame; the meshes, materials and textures found
	// are kept loaded, and the textures asked for at the detail hits need, every frame, ranked behind everything the view draws. The
	// lights are listed per cell of a grid around the camera, those behind it too.
	//
	// Skinned meshes are met as the frame poses them, the nearest RayTracingCharacters::c_MaxCharacters of them.
	//
	// Shaders read it through Include/RayTracing.slang, whose set 2 RayTracingPrograms::Layout and GetBindingSet are, and
	// Include/RayHit.slang. Main thread only, on devices with ray queries.
	class RayTracingScene
	{
	public:
		struct Frame
		{
			const RenderScene* Scene = nullptr;
			RenderSceneGPU* SceneGPU = nullptr;
			AssetManagerBase* Manager = nullptr; // What Assets resolves through (null: no assets)
			AssetResolveCache* Assets = nullptr;
			const SceneCamera* Camera = nullptr;
			float ViewportHeight = 0.0f;
			const ProxyVisibilityFilter* Filter = nullptr;
			std::vector<VisibleTextureUse>* Textures = nullptr; // What the frame reports to the texture streamer: hits' textures are added
			GPUPassTimer* Timer = nullptr; // In the scene's own stage; the characters' work is timed as another (null: not timed)
		};

		// The most slots a frame looks up, of those that changed or wait for an asset or a structure: a level or a texture that comes a
		// few frames later does no harm. A structure that moved is followed at once, without a look-up.
		static constexpr uint32_t c_MaxMeshLookups = 256;
		static constexpr uint32_t c_MaxMaterialLookups = 64;

		RayTracingScene(nvrhi::IDevice* device, Ref<const RayTracingPrograms> programs, std::string name);
		~RayTracingScene();

		RayTracingScene(const RayTracingScene&) = delete;
		RayTracingScene& operator=(const RayTracingScene&) = delete;

		// Records the frame's top level, records and lights into the command list. Returns false, with the reason, when something
		// could not be made: nothing may trace in that frame.
		bool Update(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings, std::string& outError);

		// Whether every mesh in reach was met once since this scene came: until then rays pass through what is still on its way, and
		// what traces keeps its way without rays. Meshes and characters that come later do not take it back; those that cannot
		// be traced (failed, without triangles, characters beyond the nearest) do not hold it up.
		bool IsReady() const { return m_Ready; }
		// How far what rays meet may lie off what is drawn in the latest Update's frame (meters; 0: every mesh was met at its full detail).
		float GetLevelError() const { return m_LevelErrorMet; }
		// Whether it was for this render scene, or the one it is a clone of: before the frame's Update.
		bool IsReadyFor(const RenderScene& scene) const;
		// Changes with every change of the triangles rays meet of any mesh (another level of detail, one that arrived or went)
		// or character (another pose too).
		uint64_t GetGeometryVersion() const { return m_GeometryVersion; }
		// Changes when a texture of what rays meet is read at another level than before: one that came or was replaced, that got finer
		// levels the settings ask for (each step of their fade too) or lost levels they ask for. Other textures, and levels finer than
		// asked for, change nothing. Works them out when the texture table changed: after Update, in frames that need to know.
		uint64_t FollowTextureLevels(AssetResolveCache& assets);
		// Set 2 of a pipeline made with RayTracingPrograms::Layout: the latest Update's, to be read every frame.
		nvrhi::IBindingSet* GetBindingSet() const { return m_BindingSet; }
		nvrhi::rt::IAccelStruct* GetTopLevel() const { return m_TopLevel; }
		nvrhi::IBuffer* GetMeshBuffer() const { return m_RayMeshBuffer; } // RenderData::RayMesh per mesh slot
		nvrhi::IBuffer* GetInstanceBuffer() const { return m_Instances; } // nvrhi::rt::InstanceDesc per proxy
		nvrhi::IBuffer* GetRecordBuffer() const { return m_Records; }     // RenderData::RayRecord per instance of the scene
		nvrhi::IBuffer* GetLightGridBuffer() const { return m_LightGrid; }
		// The animators of the skinned meshes rays meet, each once: for whoever poses only what is seen (ISkinningPoses::ReportVisible).
		std::span<const entt::entity> GetAnimators() const { return m_Characters.GetAnimators(); }
		// The skinned meshes rays meet as of the latest Update, by ascending proxy.
		std::span<const RenderData::RayCharacter> GetCharacters() const { return m_Characters.GetEntries(); }
		// The level of detail rays meet of a mesh slot, or -1 when they meet nothing of it.
		int32_t GetMeshLevel(uint32_t slot) const;
		const RaySceneStats& GetStats() const { return m_Stats; }

		// The light grid's place around a camera: the same for every position within a cell of its finest level.
		static RenderData::RayLightGridParameters PlaceLightGrid(const glm::dvec3& camera);
	private:
		// What rays meet of a mesh slot.
		struct MeshState
		{
			AssetHandle Mesh = UUID::Null(); // Null: nothing in reach shows the slot's mesh
			uint64_t Version = 0;            // RenderSceneGPU::GetMeshSlotVersion of the latest look-up
			GeometryHandle Geometry = 0;     // 0: not loaded
			float Scale = 0.0f;              // What Level was chosen for, with the limit of its error
			float LevelError = -1.0f;
			uint32_t Level = 0;              // The level chosen, and its structure
			AccelerationStructureHandle Structure = c_InvalidAccelerationStructure;
			uint32_t StandInLevel = 0;       // An earlier choice, met while the chosen one's structure is built
			AccelerationStructureHandle StandIn = c_InvalidAccelerationStructure;
			uint32_t MetLevel = 0;
			bool Met = false;
			bool Waiting = false;            // For its asset or its structure
			bool Queued = false;             // In m_MeshQueue
			bool Listed = false;             // In m_WaitingMeshes
			bool Skinned = false;            // Loaded, and met as characters (m_Characters)
			bool SkinnedListed = false;      // In m_SkinnedMeshes
		};
		// A texture of a material, as the streamer is told of it (VisibleTextureUse).
		struct MaterialTexture
		{
			AssetHandle Texture = UUID::Null();
			uint32_t Size = 0;
			uint32_t MipCount = 0;

			bool operator==(const MaterialTexture&) const = default;
		};
		struct MaterialState
		{
			AssetHandle Material = UUID::Null(); // Null: nothing in reach shows the slot's material
			uint64_t Version = 0;                // RenderSceneGPU::GetMaterialSlotVersion of the latest look-up
			std::vector<MaterialTexture> Textures; // Those loaded
			std::vector<AssetHandle> WaitingTextures;
			float UVScale = 1.0f;
			bool BoxProjected = false;
			bool Glass = false;
			bool Blended = false;
			bool Coated = false;
			bool Occluded = false;               // By an occlusion map
			bool Waiting = false;                // For the material or one of its textures
			bool Queued = false;                 // In m_MaterialQueue
			bool Listed = false;                 // In m_WaitingMaterials
		};

		// Forgets the scene before.
		void ResetScene();
		// Another GPU copy of the same meshes (a clone's): what was met of those it holds alike goes on.
		void FollowCopy(const Frame& frame);
		void MarkMeshesDirty(uint32_t first, uint32_t end);
		void UpdateMeshes(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings);
		// Queues the slots whose mesh, scale or level of detail may be another than looked up, and lets go of those out of reach.
		void FindChangedMeshes(const Frame& frame, const RaySceneSettings& settings);
		void LookUpMesh(const Frame& frame, const RaySceneSettings& settings, MeshAccelerationStructures& structures, uint32_t slot);
		// What rays meet of the slot now, from the structures it holds.
		void MeetMesh(const AccelerationStructures& built, uint32_t slot);
		// Rays meet nothing of the slot until it is looked up again.
		void ForgetMesh(uint32_t slot);
		void SetMet(uint32_t slot, uint64_t address, uint32_t level, bool waiting);
		void UpdateMaterials(const Frame& frame, const RaySceneSettings& settings);
		void FindChangedMaterials(const Frame& frame);
		void LookUpMaterial(const Frame& frame, uint32_t slot);
		void ForgetMaterial(uint32_t slot);
		// Takes a slot's kinds into the counts of RaySceneStats (`sign` 1) or out of them (-1).
		void CountMaterialKinds(const MaterialState& state, int32_t sign);
		void CountWaitingTextures();
		// The textures' use of the frame, from what is known of the materials.
		void BuildTextureUses(const RaySceneSettings& settings, float viewportHeight);
		// Keeps what the look-ups found loaded.
		void KeepAssets(const Frame& frame);
		bool UpdateCharacters(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings);
		bool UpdateLights(nvrhi::ICommandList* commandList, const Frame& frame);
		bool EnsureBuffers(const Frame& frame, std::string& outError);
		bool EnsureBuffer(nvrhi::BufferHandle& buffer, uint64_t elements, uint32_t stride, const char* name, bool buildInput, std::string& outError);
		// The set `desc` describes: the one in hand when nothing it names changed.
		bool EnsureBindingSet(nvrhi::BindingSetHandle& set, const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout);
		void CollectResources(std::vector<nvrhi::ResourceHandle>& resources);
	private:
		nvrhi::DeviceHandle m_Device;
		std::string m_Name;
		RaySceneStats m_Stats;
		uint64_t m_SceneId = 0;
		bool m_Ready = false;

		RaySceneUsage m_Usage;
		std::vector<float> m_UVDensities; // Per mesh slot (RaySceneUsage::Update)
		std::vector<MeshState> m_Meshes;
		std::vector<RenderData::RayMesh> m_RayMeshes;
		std::vector<MaterialState> m_Materials;
		// Slots to look up because they changed (first come, first served), and those looked up that wait, asked again in turns.
		std::deque<uint32_t> m_MeshQueue;
		std::vector<uint32_t> m_WaitingMeshes;
		std::deque<uint32_t> m_MaterialQueue;
		std::vector<uint32_t> m_WaitingMaterials;
		size_t m_NextWaitingMesh = 0;
		size_t m_NextWaitingMaterial = 0;
		std::vector<uint32_t> m_SkinnedMeshes; // Slots
		uint32_t m_NextMesh = 0;     // Whose structures are asked for again next
		uint32_t m_LevelsMet = 0;    // Mesh slots met at a level above the full one
		float m_LevelErrorMet = 0.0f;
		uint32_t m_MeshesWaiting = 0;
		uint32_t m_MaterialsWaiting = 0;
		bool m_WaitingTexturesChanged = false;
		std::vector<AssetHandle> m_WaitingTextures; // Scratch of CountWaitingTextures
		uint64_t m_GeometryVersion = 0;
		uint32_t m_DirtyMeshFirst = 0; // Slots of m_RayMeshes the buffer does not hold yet: [first, end)
		uint32_t m_DirtyMeshEnd = 0;
		// What the slots were last compared with.
		const RenderSceneGPU* m_SceneGPU = nullptr; // Compared, never followed
		uint64_t m_StructuresVersion = 0;
		uint64_t m_MeshSlotsVersion = 0;
		uint64_t m_MeshUsageVersion = 0;
		uint64_t m_MaterialSlotsVersion = 0;
		uint64_t m_MaterialUsageVersion = 0;
		float m_LevelError = -1.0f;
		// What is kept loaded, half of it a frame: the meshes and materials by their slots (null: nothing), each texture once.
		std::vector<AssetHandle> m_KeptMeshes;
		std::vector<AssetHandle> m_KeptMaterials;
		std::vector<AssetHandle> m_KeptTextures;
		bool m_KeepOdd = false;
		bool m_KeepNewTextures = false;
		// The textures' use as every frame reports it, and what it was worked out for.
		std::vector<VisibleTextureUse> m_TextureUses;
		bool m_TextureUsesChanged = false;
		float m_TextureUsesDetail = 0.0f;
		float m_TextureUsesHeight = 0.0f;
		// The textures of m_TextureUses, each once with the finest level it is asked for at, and what the GPU read of them when
		// FollowTextureLevels last looked.
		struct TextureLevel
		{
			AssetHandle Texture = UUID::Null();
			uint32_t Wanted = 0;
			uint32_t TableIndex = 0;
			float Level = -1.0f; // The finest level read, fades included; below 0 while it is not loaded

			bool IsReadAlike(const TextureLevel& other) const { return Texture == other.Texture && TableIndex == other.TableIndex && Level == other.Level; }
		};
		std::vector<TextureLevel> m_WantedLevels;
		std::vector<TextureLevel> m_ReadLevels;
		bool m_WantedLevelsChanged = false;
		uint64_t m_TextureTableVersion = 0;
		uint64_t m_TextureLevelsVersion = 0;

		RayTracingCharacters m_Characters;
		std::vector<RenderData::RayCharacter> m_RayCharacters; // As m_RayCharacterBuffer holds them

		RenderData::RayLightGridParameters m_LightGridPlace;
		uint64_t m_LightGridVersion = 0; // RenderLights::GetVersion of the grid's lights
		uint64_t m_LightGridSceneId = 0;
		bool m_LightGridBuilt = false;

		Ref<const RayTracingPrograms> m_Programs;
		nvrhi::BindingSetHandle m_BindingSet;
		nvrhi::BindingSetHandle m_InstanceSet;
		nvrhi::BindingSetHandle m_LightGridSet;
		nvrhi::BufferHandle m_RayMeshBuffer;
		nvrhi::BufferHandle m_RayCharacterBuffer;
		nvrhi::BufferHandle m_Instances;
		nvrhi::BufferHandle m_Records;
		nvrhi::BufferHandle m_LightGrid;
		nvrhi::BufferHandle m_Constants;
		nvrhi::rt::AccelStructHandle m_TopLevel;
		uint64_t m_TopLevelBytes = 0;
	};

}
