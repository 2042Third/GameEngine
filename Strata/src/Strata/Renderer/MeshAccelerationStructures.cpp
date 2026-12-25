#include "stpch.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"

#include "Strata/Renderer/GeometryPool.h"

#include <algorithm>
#include <utility>

namespace Strata
{

	MeshAccelerationStructures::MeshAccelerationStructures(AccelerationStructures& structures, const Ref<GeometryPool>& pool)
		: m_Structures(structures), m_Pool(pool)
	{
	}

	namespace
	{

		// The levels of the submesh that has the most.
		uint32_t CountLevels(const Mesh& mesh)
		{
			size_t levels = 0;
			for (const Submesh& submesh : mesh.GetSubmeshes())
				levels = std::max(levels, submesh.LODs.size());
			return static_cast<uint32_t>(levels);
		}

	}

	uint32_t MeshAccelerationStructures::ChooseLevel(const Mesh& mesh, float maxError)
	{
		const uint32_t levels = CountLevels(mesh);
		uint32_t chosen = 0;
		for (uint32_t level = 1; level < levels; level++)
		{
			for (const Submesh& submesh : mesh.GetSubmeshes())
			{
				// A submesh that has run out of levels keeps its last one, which an earlier round judged.
				if (level >= submesh.LODs.size())
					continue;
				// An error of 0 is an unknown one. Written so that a NaN limit chooses full detail.
				const float error = submesh.LODs[level].Error;
				if (!(error > 0.0f && error <= maxError))
					return chosen;
			}
			chosen = level;
		}
		return chosen;
	}

	uint32_t MeshAccelerationStructures::CountTriangles(const Mesh& mesh, uint32_t level)
	{
		uint32_t triangles = 0;
		for (const Submesh& submesh : mesh.GetSubmeshes())
		{
			if (!submesh.LODs.empty())
				triangles += submesh.LODs[std::min<size_t>(level, submesh.LODs.size() - 1)].IndexCount / 3;
		}
		return triangles;
	}

	bool MeshAccelerationStructures::Describe(const Mesh& mesh, uint32_t level, const GeometryPool& pool, std::vector<AccelerationGeometry>& outGeometries)
	{
		const GeometryAllocation* allocation = mesh.GetGeometry();
		return allocation && allocation->Arena == GeometryArena::Static && DescribeAt(mesh, level, pool, allocation->FirstVertex, outGeometries);
	}

	bool MeshAccelerationStructures::DescribeAt(const Mesh& mesh, uint32_t level, const GeometryPool& pool, uint32_t firstVertex,
		std::vector<AccelerationGeometry>& outGeometries)
	{
		const GeometryAllocation* allocation = mesh.GetGeometry();
		if (!allocation)
			return false;
		for (const Submesh& submesh : mesh.GetSubmeshes())
		{
			AccelerationGeometry& geometry = outGeometries.emplace_back();
			geometry.Positions = pool.GetPositionBuffer(GeometryArena::Static);
			geometry.PositionOffset = (static_cast<uint64_t>(firstVertex) + submesh.BaseVertex) * GeometryPool::c_PositionStride;
			geometry.VertexCount = submesh.VertexCount;
			geometry.Indices = pool.GetIndexBuffer();
			// A submesh without triangles stays, so that the geometries' indices are the submeshes'.
			if (submesh.LODs.empty())
				continue;
			const MeshLOD& lod = submesh.LODs[std::min<size_t>(level, submesh.LODs.size() - 1)];
			geometry.IndexOffset = (static_cast<uint64_t>(allocation->FirstIndex) + lod.IndexOffset) * GeometryPool::c_IndexStride;
			geometry.IndexCount = lod.IndexCount;
		}
		return true;
	}

	uint64_t MeshAccelerationStructures::Request(const Ref<Mesh>& mesh, uint32_t level, AccelerationStructureHandle* outStructure)
	{
		if (outStructure)
			*outStructure = c_InvalidAccelerationStructure;
		if (!mesh || mesh->IsSkinned() || !mesh->GetGeometry())
			return 0;
		m_Structures.MarkInUse();
		// Every level beyond the last is the last one, and its structure.
		level = std::min(level, std::max(CountLevels(*mesh), 1u) - 1);
		const Key key { mesh.get(), level };
		if (const auto found = m_Indices.find(key); found != m_Indices.end())
		{
			Entry& entry = m_Entries[found->second];
			if (entry.Source.lock() == mesh)
			{
				entry.LastRequest = m_Frame;
				if (outStructure)
					*outStructure = entry.Structure;
				return m_Structures.GetAddress(entry.Structure);
			}
			Erase(found->second);
		}
		// The geometry is looked up when the structure's turn comes: the pool may move it until then.
		const std::weak_ptr<Mesh> source = mesh;
		Entry entry;
		entry.Of = key;
		entry.Source = source;
		entry.LastRequest = m_Frame;
		entry.Structure = m_Structures.Request(fmt::format("mesh {} (level {})", static_cast<uint64_t>(mesh->Handle), level),
			[source, pool = m_Pool, level](std::vector<AccelerationGeometry>& outGeometries)
		{
			const Ref<Mesh> locked = source.lock();
			const Ref<GeometryPool> geometry = pool.lock();
			return locked && geometry && Describe(*locked, level, *geometry, outGeometries);
		});
		if (outStructure)
			*outStructure = entry.Structure;
		m_Indices[key] = m_Entries.size();
		m_Entries.push_back(std::move(entry));
		return 0;
	}

	void MeshAccelerationStructures::Erase(size_t index)
	{
		m_Structures.Remove(m_Entries[index].Structure);
		m_Indices.erase(m_Entries[index].Of);
		if (index + 1 < m_Entries.size())
		{
			m_Entries[index] = std::move(m_Entries.back());
			m_Indices[m_Entries[index].Of] = index;
		}
		m_Entries.pop_back();
	}

	void MeshAccelerationStructures::BeginFrame()
	{
		m_Frame++;
		for (size_t count = std::min(c_CheckedPerFrame, m_Entries.size()); count > 0; count--)
		{
			if (m_NextChecked >= m_Entries.size())
				m_NextChecked = 0;
			const Entry& entry = m_Entries[m_NextChecked];
			// The last entry takes an erased one's place: it is checked next.
			if (entry.Source.expired() || m_Frame - entry.LastRequest > c_UnusedFrames)
				Erase(m_NextChecked);
			else
				m_NextChecked++;
			if (m_Entries.empty())
				break;
		}
	}

}
