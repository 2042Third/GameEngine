#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/Mesh.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class GeometryPool;

	// The acceleration structures of meshes, one per mesh and level of detail that something traces
	// (Renderer::GetMeshAccelerationStructures): each submesh is a geometry of its mesh's structure, in the mesh's order, so a
	// hit's geometry index is its submesh. Like assets, structures are asked for every frame: what nothing asked for in
	// c_UnusedFrames frames goes, and so does a mesh's when the mesh goes. Skinned meshes have none here: their triangles
	// follow a pose, an instance's own (RayTracingCharacters). Main thread only.
	class MeshAccelerationStructures
	{
	public:
		static constexpr uint32_t c_UnusedFrames = 600;
		// The structures a frame checks for meshes that went and for disuse.
		static constexpr size_t c_CheckedPerFrame = 64;

		MeshAccelerationStructures(AccelerationStructures& structures, const Ref<GeometryPool>& pool);

		// The structure of a level of detail (the last one a submesh has, for a submesh with fewer): what the instances of a
		// top-level structure name it by, until the next frame. 0 while it is not built, or when there is nothing to trace: a mesh
		// not uploaded yet, a skinned one, one without triangles. Once per mesh and level a frame, never per instance: it looks
		// the mesh up, and ChooseLevel walks its submeshes and levels. `outStructure`: the structure itself (invalid when there is
		// nothing to trace), whose address and state AccelerationStructures tells without a look-up. Who keeps it calls
		// AccelerationStructures::MarkInUse every frame and still requests it well within c_UnusedFrames.
		uint64_t Request(const Ref<Mesh>& mesh, uint32_t level, AccelerationStructureHandle* outStructure = nullptr);

		// The coarsest level of detail within `maxError` of the full one, in the mesh's own units: the last level at which every
		// submesh's surface is known to depart from its full detail by no more (MeshLOD::Error). 0 when none is.
		static uint32_t ChooseLevel(const Mesh& mesh, float maxError);
		// The triangles of the level's geometries (Describe).
		static uint32_t CountTriangles(const Mesh& mesh, uint32_t level);
		// The geometries of a level where the pool holds the mesh now; false while the mesh is not uploaded, or for a skinned one.
		static bool Describe(const Mesh& mesh, uint32_t level, const GeometryPool& pool, std::vector<AccelerationGeometry>& outGeometries);
		// The same of a mesh whose vertices lie in the static arena from `firstVertex` on instead of at its own place (a skinned
		// one's, posed there); false while the mesh is not uploaded.
		static bool DescribeAt(const Mesh& mesh, uint32_t level, const GeometryPool& pool, uint32_t firstVertex, std::vector<AccelerationGeometry>& outGeometries);

		// Lets go of what is no longer needed (Renderer::BeginFrame, before AccelerationStructures::Update).
		void BeginFrame();
		size_t GetCount() const { return m_Entries.size(); }
	private:
		struct Key
		{
			const Mesh* Source = nullptr;
			uint32_t Level = 0;

			bool operator==(const Key&) const = default;
		};
		struct KeyHash
		{
			size_t operator()(const Key& key) const { return std::hash<const void*>()(key.Source) ^ (static_cast<size_t>(key.Level) * 0x9E3779B97F4A7C15ull); }
		};
		struct Entry
		{
			Key Of;
			std::weak_ptr<Mesh> Source; // Another mesh may take a gone one's address
			AccelerationStructureHandle Structure = c_InvalidAccelerationStructure;
			uint64_t LastRequest = 0;
		};

		void Erase(size_t index);
	private:
		AccelerationStructures& m_Structures;
		std::weak_ptr<GeometryPool> m_Pool;
		std::vector<Entry> m_Entries;
		std::unordered_map<Key, size_t, KeyHash> m_Indices; // Into m_Entries
		size_t m_NextChecked = 0;
		uint64_t m_Frame = 1;
	};

}
