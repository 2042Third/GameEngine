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
		bool Short = false;          // There was no memory to build it anew a short while ago: it is refitted only
		uint32_t FramesSinceBuild = 0;
		uint32_t FramesRefitted = 0; // Since its first refit after that build (0: it had none, and is as good as new)
		float Drift = 0.0f;          // How far its pose is from the one it was built at (MeasurePoseDrift)
		uint32_t Triangles = 0;
	};

	// A refit is cheap, but the tree it keeps was made for the pose it was built at: rays take longer through it the farther the
	// limbs went. So a structure is built anew c_CharacterRebuildFrames after its first refit, and sooner when its
	// pose went farther than c_CharacterMaxDrift. A frame that builds one costs almost what a frame that builds thirty does (0.24 and
	// 0.32 ms with 64 characters of 10,000 triangles on an RTX 5090, where refits alone take 0.05 ms), so those that are due
	// take along those that will be soon: few frames build many. The most overdue come first, and the others are refitted
	// meanwhile. New characters have limits of their own.
	constexpr uint32_t c_CharacterRebuildFrames = 60;
	constexpr float c_CharacterMaxDrift = 0.25f;
	constexpr uint32_t c_CharacterMinRebuildFrames = 10; // ...but one in wild motion no more often than this
	constexpr float c_CharacterRebuildAlong = 0.5f;      // The share of the frames or of the drift from which one goes along
	constexpr uint32_t c_MaxCharacterRebuilds = 32;
	constexpr uint32_t c_MaxCharacterRebuildTriangles = 400'000; // One larger is a frame's only one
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
	// exist only while the view's vertex shader draws them. The nearest skinned proxies within reach are chosen, animator by
	// animator, until the next one's meshes would be more than c_MaxCharacters: they are met together or not at all. A frame
	// reads c_MinProxiesPerFrame of them, or a c_CycleFrames'th of a larger crowd, and chooses anew once it has read all, so a
	// scene of few skinned meshes chooses every frame; a new scene, a mesh that arrives and a camera that jumps read all at once.
	//
	// Those whose palette changed are skinned once by a compute shader into ranges of their own in the geometry pool's static
	// arena, from the palettes the view draws them with: rays meet the pose, and the place between two fixed steps, that the same
	// frame shows. Their dynamic acceleration structures follow in the same command list, refitted or built anew
	// (PlanCharacterWork). A mesh without a pose is there in its bind pose, as the view draws it. What stands still takes no work of
	// the GPU once built. Main thread only.
	class RayTracingCharacters
	{
	public:
		static constexpr uint32_t c_MaxCharacters = 64; // Skinned meshes: a character made of several counts as many
		static constexpr uint32_t c_MinProxiesPerFrame = 256;
		static constexpr uint32_t c_CycleFrames = 32;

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

		RayTracingCharacters(nvrhi::IDevice* device, Ref<const VertexSkinning> skinning);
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
		// Whether Record posed any of them anew, or its structure caught up with its vertices: rays meet other triangles than before.
		bool HasMoved() const { return m_Moved; }
		// Whether any of them is met at a level of detail above the full one.
		bool HasLevels() const { return m_HasLevels; }
		// The animators that pose them, each once: they are seen, whether or not the view shows their meshes.
		std::span<const entt::entity> GetAnimators() const { return m_Animators; }

		const RayCharacterStats& GetStats() const { return m_Stats; }
	private:
		struct Character
		{
			uint32_t Proxy = 0;
			entt::entity Entity = entt::null;
			uint32_t MeshSlot = 0;
			std::weak_ptr<Mesh> Source;   // What the range and the structure are of: a mesh loaded anew may have its geometry handle
			bool Current = false;         // Source is what the frame draws
			bool Refused = false;         // The pool can never hold its vertices
			GeometryHandle Geometry = c_InvalidGeometry; // Source's place in the skinned arena
			GeometryHandle Posed = c_InvalidGeometry;    // Its posed vertices' in the static one
			uint32_t PosedVertices = 0;                  // What Posed was asked for: the range's own count holds its placing room too
			AccelerationStructureHandle Structure = c_InvalidAccelerationStructure;
			uint32_t Palette = VertexSkinJob::c_BindPose;
			uint64_t PaletteVersion = 0;
			bool Stale = true;            // The posed vertices are not the palette's
			bool Behind = true;           // The structure is not of the posed vertices
			float Scale = 0.0f;           // What Level was chosen for, with the limit of its error
			float LevelError = -1.0f;
			uint32_t Level = 0;           // Wanted, and built
			uint32_t BuiltLevel = 0;
			uint32_t BuiltTriangles = 0;
			CharacterBuildState Build;
			uint64_t ShortUntil = 0;      // The frame from which it may be built anew again
			std::vector<glm::vec3> BuiltCenters; // The joints' at the latest build
		};

		struct Candidate
		{
			float Distance = 0.0f;
			entt::entity Animator = entt::null; // Or its own entity
			uint32_t Proxy = 0;
		};

		// A character of the frame whose structure may need work.
		struct PlannedCharacter
		{
			size_t Owner = 0; // Into m_Characters
			const Mesh* Source = nullptr;
		};
		// Whose an entry of m_Builds is, and where its geometries and its joints' centers are.
		struct BuildOwner
		{
			size_t Owner = 0; // Into m_Characters
			size_t FirstGeometry = 0;
			size_t GeometryCount = 0;
			size_t FirstCenter = 0;
			size_t CenterCount = 0;
		};

		void Release(Character& character);
		void ReleaseBindings();
		// The proxies to be met (m_Chosen, ascending), and their characters.
		void Choose(const Frame& frame);
		// Reads the frame's share of the skinned proxies into m_Found, or all of them; true when none is left.
		bool ReadProxies(const Frame& frame, bool all);
		// Chooses the nearest of what was found and of those met.
		void SelectNearest(const Frame& frame);
		bool IsMet(uint32_t proxy) const;
		// Whether the proxy is drawn and uploaded, and its bounds within reach and large enough (RayTracing/BuildInstances.comp's
		// IsInReach).
		static bool IsInReach(const Frame& frame, uint32_t proxy, float& outDistance);
		static bool IsSkinnedMesh(const Frame& frame, uint32_t slot);
		void MarkChangedPalettes(const RenderScene& scene);
		// Gives the character the range and the structure of the mesh; anew when it had another object's.
		void FollowMesh(Character& character, const Ref<Mesh>& mesh, GeometryPool& pool, AccelerationStructures& structures);
	private:
		nvrhi::DeviceHandle m_Device;
		Ref<const VertexSkinning> m_Skinning;
		std::weak_ptr<GeometryPool> m_Pool;
		std::vector<Character> m_Characters; // By ascending proxy
		bool m_AllStale = true;              // The posed vertices are of no palette
		uint64_t m_PoolBuffers = 0;          // GeometryPool::GetBufferVersion of the posed vertices
		uint64_t m_Frames = 0;
		RayCharacterStats m_Stats;
		// The running cycle through the skinned proxies: what it found besides those met, and the next to read.
		std::vector<Candidate> m_Found;
		std::vector<uint32_t> m_ReadSlots;
		size_t m_NextSlot = 0; // Into m_ReadSlots
		size_t m_NextUser = 0;
		uint32_t m_LeftOut = 0;
		// What reads all of them at once when it changes.
		bool m_ReadAll = true;
		bool m_Deferred = false; // Proxies waited for their upload
		glm::dvec3 m_Camera = glm::dvec3(0.0);
		float m_Reach = 0.0f;
		float m_MinAngle = 0.0f;
		// The frame's, kept for their memory.
		std::vector<uint32_t> m_Chosen;
		std::vector<entt::entity> m_NearestAnimators;
		std::vector<Character> m_NextCharacters;
		std::vector<VertexSkinJob> m_Jobs;
		std::vector<PlannedCharacter> m_Planned;
		std::vector<CharacterBuildState> m_States; // Per planned one
		std::vector<CharacterWork> m_Work;
		std::vector<AccelerationGeometry> m_Geometries;
		std::vector<AccelerationStructures::DynamicBuild> m_Builds;
		std::vector<BuildOwner> m_BuildOwners; // Per build
		std::vector<RenderData::RayCharacter> m_Entries;
		bool m_HasLevels = false;
		bool m_Moved = false;
		std::vector<entt::entity> m_Animators;
		std::vector<glm::vec3> m_Centers;
		std::vector<glm::vec3> m_BuildCenters;
		nvrhi::BindingSetHandle m_BindingSet;
	};

}
