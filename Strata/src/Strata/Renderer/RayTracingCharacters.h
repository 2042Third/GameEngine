#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/RayTracingData.h"
#include "Strata/Renderer/VertexSkinning.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Strata
{

	class AssetResolveCache;
	class Mesh;
	class RenderScene;
	class RenderSceneGPU;

	// What a frame does to the acceleration structure of a character.
	enum class CharacterWork : uint8_t
	{
		None = 0, // It is as its vertices are
		Refit,    // Its tree stays and follows the vertices
		Build,    // It is built anew
		Wait      // It has none yet, and its turn has not come
	};

	// What PlanCharacterWork decides from.
	struct CharacterBuildState
	{
		bool Built = false;
		bool Moved = false;          // Its vertices are others than the structure's
		bool OtherLevel = false;     // It should be of another level of detail
		uint32_t FramesSinceBuild = 0;
		uint32_t RefitsSinceBuild = 0;
		float Drift = 0.0f;          // How far its pose is from the one it was built at (MeasurePoseDrift)
		uint32_t Triangles = 0;
	};

	// A refit is cheap, but the tree it keeps was made for the pose it was built at: rays take longer through it the farther the
	// limbs went. So a structure that is refitted every frame is built anew after c_CharacterRebuildFrames, and sooner when its
	// pose went farther than c_CharacterMaxDrift; a frame builds only a few anew, the most overdue first, and refits the others
	// meanwhile. New characters come first, within the frame's own limits.
	constexpr uint32_t c_CharacterRebuildFrames = 60;
	constexpr float c_CharacterMaxDrift = 0.25f;
	constexpr uint32_t c_CharacterMinRebuildFrames = 10; // ...but one in wild motion no more often than this
	constexpr uint32_t c_MaxCharacterRebuilds = 4;
	constexpr uint32_t c_MaxCharacterRebuildTriangles = 200'000; // One larger is a frame's only one
	constexpr uint32_t c_MaxCharacterFirstBuilds = 32;
	constexpr uint32_t c_MaxCharacterFirstTriangles = 1'000'000;

	// Writes the frame's work per character. The same states give the same work: ties go to the first.
	void PlanCharacterWork(std::span<const CharacterBuildState> states, std::span<CharacterWork> outWork);

	// How far the parts of a posed mesh moved against each other since `builtCenters`, as a share of `size` (the mesh's own): the
	// largest move of a joint's center less the mean of all of them, since a tree that moves as a whole is as good as it was.
	float MeasurePoseDrift(std::span<const glm::vec3> builtCenters, std::span<const glm::vec3> centers, float size);

	struct RayCharacterStats
	{
		uint32_t Characters = 0; // Met by rays
		uint32_t Waiting = 0;    // Chosen, and not met yet: their turn, or memory, has not come
		uint32_t LeftOut = 0;    // In reach beyond RayTracingCharacters::c_MaxCharacters: the farthest
		uint32_t Skinned = 0;    // Posed by the frame, and their structures refitted and built
		uint32_t Refits = 0;
		uint32_t Builds = 0;
		uint64_t Triangles = 0;  // Of those met
		uint64_t VertexBytes = 0; // Their posed vertices' room in the geometry pool
	};

	// The skinned meshes of the ray tracing scene (RayTracingScene), which rays pass through otherwise: a posed mesh's triangles
	// exist only while the view's vertex shader draws them. Every frame the nearest c_MaxCharacters of the scene's skinned
	// proxies within reach are chosen (the farther ones are left out; meshes of one animator come and go together), and those
	// whose palette changed are skinned once by a compute shader into ranges of their own in the geometry pool's static arena,
	// from the palettes the view draws them with: rays meet the pose, and the place between two fixed steps, that the same frame
	// shows. Their dynamic acceleration structures follow in the same command list, refitted or built anew (PlanCharacterWork).
	// A mesh without a pose is there in its bind pose, as the view draws it, and costs nothing once built. Main thread only.
	class RayTracingCharacters
	{
	public:
		static constexpr uint32_t c_MaxCharacters = 64; // Skinned meshes: a character made of several counts as many

		struct Frame
		{
			const RenderScene* Scene = nullptr;
			const RenderSceneGPU* SceneGPU = nullptr;
			AssetResolveCache* Assets = nullptr;
			glm::dvec3 Camera = glm::dvec3(0.0);
			float Reach = 0.0f;      // RaySceneSettings
			float MinAngle = 0.0f;
			float LevelError = 0.0f;
			std::span<const uint32_t> MeshSlots; // The skinned meshes in reach
		};

		RayTracingCharacters(nvrhi::IDevice* device, Ref<const VertexSkinning> skinning, std::string name);
		~RayTracingCharacters();

		RayTracingCharacters(const RayTracingCharacters&) = delete;
		RayTracingCharacters& operator=(const RayTracingCharacters&) = delete;

		// Another scene: every character goes.
		void Reset();
		// A clone of the scene, whose proxies are the same: the characters stay, and are posed anew.
		void FollowClone(const RenderScene& clone);

		// Chooses the frame's characters and what they need; HasWork says whether Record has anything to record.
		void Prepare(const Frame& frame);
		bool HasWork() const { return !m_Jobs.empty() || !m_Builds.empty(); }
		// Records the skinning, the refits and the builds. False when something the device needs could not be made (nothing is
		// recorded then).
		bool Record(nvrhi::ICommandList* commandList, const RenderSceneGPU& sceneGPU);
		// What rays meet of the characters, by ascending proxy, after Record.
		std::span<const RenderData::RayCharacter> GetEntries() const { return m_Entries; }
		// Whether any of them is met at a level of detail above the full one.
		bool HasLevels() const { return m_HasLevels; }
		// The animators that pose them, each once: they are seen, whether or not the view shows their meshes.
		std::span<const entt::entity> GetAnimators() const { return m_Animators; }

		const RayCharacterStats& GetStats() const { return m_Stats; }
		void CollectResources(std::vector<nvrhi::ResourceHandle>& resources) const;
	private:
		struct Character
		{
			uint32_t Proxy = 0;
			entt::entity Entity = entt::null;
			uint32_t MeshSlot = 0;
			GeometryHandle Source = c_InvalidGeometry; // The mesh's place in the skinned arena
			GeometryHandle Posed = c_InvalidGeometry;  // Its posed vertices' in the static one
			AccelerationStructureHandle Structure = c_InvalidAccelerationStructure;
			uint32_t Palette = VertexSkinJob::c_BindPose;
			bool Stale = true;            // The posed vertices are not the palette's
			bool Behind = true;           // The structure is not of the posed vertices
			float Scale = 0.0f;           // What Level was chosen for, with the limit of its error
			float LevelError = -1.0f;
			uint32_t Level = 0;           // Wanted, and built
			uint32_t BuiltLevel = 0;
			CharacterBuildState Build;
			std::vector<glm::vec3> BuiltCenters; // The joints' at the latest build
		};

		struct Candidate
		{
			float Distance = 0.0f;
			entt::entity Animator = entt::null; // Or its own entity
			uint32_t Proxy = 0;
		};

		void Release(Character& character);
		// The proxies to be met, ascending.
		void Choose(const Frame& frame);
		// Whether the proxy's bounds are within reach and large enough (RayTracing/BuildInstances.comp's IsInReach).
		static bool IsInReach(const Frame& frame, uint32_t proxy, float& outDistance);
		void MarkChangedPalettes(const RenderScene& scene);
	private:
		nvrhi::DeviceHandle m_Device;
		std::string m_Name;
		Ref<const VertexSkinning> m_Skinning;
		std::weak_ptr<GeometryPool> m_Pool;
		std::vector<Character> m_Characters; // By ascending proxy
		uint64_t m_PaletteVersion = 0;       // The palettes the posed vertices are of
		bool m_AllStale = true;              // ...or none
		uint64_t m_PoolBuffers = 0;          // GeometryPool::GetBufferVersion of the posed vertices
		uint64_t m_Frames = 0;
		RayCharacterStats m_Stats;
		// The frame's
		std::vector<Candidate> m_Candidates;
		std::vector<uint32_t> m_Chosen;
		std::vector<VertexSkinJob> m_Jobs;
		std::vector<std::vector<AccelerationGeometry>> m_Geometries;
		std::vector<AccelerationStructures::DynamicBuild> m_Builds;
		std::vector<size_t> m_BuildOwners; // Into m_Characters, per build
		std::vector<RenderData::RayCharacter> m_Entries;
		bool m_HasLevels = false;
		std::vector<entt::entity> m_Animators;
		std::vector<std::pair<uint32_t, uint32_t>> m_PaletteRanges;
		std::vector<CharacterBuildState> m_States;
		std::vector<CharacterWork> m_Work;
		std::vector<glm::vec3> m_Centers;
		nvrhi::BindingSetHandle m_BindingSet;
	};

}
