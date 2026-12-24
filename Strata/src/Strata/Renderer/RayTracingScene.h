#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/RaySceneUsage.h"
#include "Strata/Renderer/RayTracingData.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	class AssetResolveCache;
	class MeshAccelerationStructures;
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
	};

	struct RaySceneStats
	{
		uint32_t Meshes = 0;        // Meshes rays can meet: their structures are built
		uint32_t MeshesWaiting = 0; // Meshes in reach still loading, or whose structures are still to be built
		uint32_t Proxies = 0;       // The top level's instances: one per proxy, those left out without a structure
		uint32_t Lights = 0;        // Records the light grid was built of
		uint32_t LightGrids = 0;    // Light grids built since the scene was made
		uint32_t MeshesChecked = 0; // Mesh slots the frame looked up
		uint32_t MaterialsChecked = 0;
		uint32_t ProxiesRead = 0;   // Proxies the main thread read (RaySceneUsage)
		uint64_t Bytes = 0;         // GPU memory of the top level, its instances, the records and the light grid
	};

	// The scene as rays meet it (Docs/DeveloperGuide.md, "Ray tracing"): one per scene renderer, made by the first frame that traces.
	// Every frame the GPU writes the top level's instances and a record per submesh from the render scene's GPU copy
	// (RenderSceneGPU), which follows the scene's change logs, and builds the top level anew, relative to the camera: the main
	// thread's work does not grow with the scene. It chooses, per mesh, the coarsest level of detail within LevelError at the largest
	// scale in reach, asks for its structure (MeshAccelerationStructures), and keeps the meshes, materials and textures rays meet
	// loaded, behind what the view draws. The lights are listed per cell of a grid around the camera, those behind it too.
	//
	// Shaders read it through Include/RayTracing.slang, whose set 2 GetBindingLayout and GetBindingSet are, and Include/RayHit.slang.
	// Skinned meshes are not in it yet. Main thread only, on devices with ray queries.
	class RayTracingScene
	{
	public:
		struct Frame
		{
			const RenderScene* Scene = nullptr;
			RenderSceneGPU* SceneGPU = nullptr;
			AssetResolveCache* Assets = nullptr;
			const SceneCamera* Camera = nullptr;
			float ViewportHeight = 0.0f;
			const ProxyVisibilityFilter* Filter = nullptr;
			std::vector<VisibleTextureUse>* Textures = nullptr; // What the frame reports to the texture streamer: hits' textures are added
		};

		RayTracingScene(nvrhi::IDevice* device, std::string name);
		~RayTracingScene();

		RayTracingScene(const RayTracingScene&) = delete;
		RayTracingScene& operator=(const RayTracingScene&) = delete;

		// Records the frame's top level, records and lights into the command list. Returns false, with the reason, when something
		// could not be made: nothing may trace in that frame.
		bool Update(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings, std::string& outError);

		// Whether every mesh in reach was met once since this scene came: until then rays pass through what is still on its way, and
		// what traces keeps its way without rays. Meshes that come later do not take it back; those that cannot be traced (failed,
		// skinned, without triangles) do not hold it up.
		bool IsReady() const { return m_Ready; }
		// Set 2 of a pipeline that traces (after the scene's and the bindless textures'); the set is the latest Update's.
		nvrhi::IBindingLayout* GetBindingLayout() const { return m_Layout; }
		nvrhi::IBindingSet* GetBindingSet() const { return m_BindingSet; }
		nvrhi::rt::IAccelStruct* GetTopLevel() const { return m_TopLevel; }
		nvrhi::IBuffer* GetInstanceBuffer() const { return m_Instances; } // nvrhi::rt::InstanceDesc per proxy
		nvrhi::IBuffer* GetRecordBuffer() const { return m_Records; }     // RenderData::RayRecord per instance of the scene
		nvrhi::IBuffer* GetLightGridBuffer() const { return m_LightGrid; }
		// The level of detail rays meet of a mesh slot, or -1 when they meet nothing of it.
		int32_t GetMeshLevel(uint32_t slot) const;
		const RaySceneStats& GetStats() const { return m_Stats; }

		// The light grid's place around a camera: the same for every position within a cell of its finest level.
		static RenderData::RayLightGridParameters PlaceLightGrid(const glm::dvec3& camera);
	private:
		// What rays meet of a mesh slot.
		struct MeshState
		{
			AssetHandle Mesh = UUID::Null();
			GeometryHandle Geometry = 0; // 0: not loaded
			float Scale = 0.0f;          // The one Level was chosen for
			uint32_t Level = 0;          // The level chosen
			uint32_t MetLevel = 0;       // The one met: an earlier choice while the chosen one's structure is built
			bool Waiting = false;
			bool Met = false;
		};
		struct MaterialState
		{
			AssetHandle Material = UUID::Null();
			bool Resolved = false; // Loaded, with its textures
		};

		// Forgets the scene before.
		void ResetScene();
		void UpdateMeshes(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings);
		void UpdateMesh(const Frame& frame, const RaySceneSettings& settings, MeshAccelerationStructures& structures, uint32_t slot);
		void UpdateMaterials(const Frame& frame, const RaySceneSettings& settings, float unitPixels);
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
		uint32_t m_NextMesh = 0;
		uint32_t m_NextMaterial = 0;
		uint32_t m_LevelsMet = 0;    // Mesh slots met at a level above the full one
		uint32_t m_DirtyMeshFirst = 0; // Slots of m_RayMeshes the buffer does not hold yet: [first, end)
		uint32_t m_DirtyMeshEnd = 0;
		// What every mesh slot was last looked up for.
		uint64_t m_MeshStructuresVersion = 0;
		uint64_t m_MeshTablesVersion = 0;
		uint64_t m_MeshSlotsVersion = 0;
		uint64_t m_MeshUsageVersion = 0;
		float m_MeshLevelError = -1.0f;

		RenderData::RayLightGridParameters m_LightGridPlace;
		uint64_t m_LightGridVersion = 0; // RenderLights::GetVersion of the grid's lights
		uint64_t m_LightGridSceneId = 0;
		bool m_LightGridBuilt = false;

		nvrhi::BindingLayoutHandle m_Layout;
		nvrhi::BindingSetHandle m_BindingSet;
		nvrhi::BindingLayoutHandle m_InstanceLayout;
		nvrhi::ComputePipelineHandle m_InstancePipeline;
		nvrhi::BindingSetHandle m_InstanceSet;
		nvrhi::BindingLayoutHandle m_LightGridLayout;
		nvrhi::ComputePipelineHandle m_LightGridPipeline;
		nvrhi::BindingSetHandle m_LightGridSet;
		nvrhi::BufferHandle m_RayMeshBuffer;
		nvrhi::BufferHandle m_Instances;
		nvrhi::BufferHandle m_Records;
		nvrhi::BufferHandle m_LightGrid;
		nvrhi::BufferHandle m_Constants;
		nvrhi::rt::AccelStructHandle m_TopLevel;
		uint64_t m_TopLevelBytes = 0;
	};

}
