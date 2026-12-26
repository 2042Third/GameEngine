#include <doctest/doctest.h>

#include "Perf/PerfUtils.h"

#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshFactory.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// A closed slab with a grid of whole units on both sides: twice the terrain's vertices and triangles. The lower side
	// meets the upper one along the border, where both have vertices of their own.
	Ref<Mesh> CreateSlab(uint32_t cells)
	{
		const uint32_t corners = cells + 1;
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		for (const bool lower : { false, true })
		{
			const uint32_t first = static_cast<uint32_t>(positions.size());
			for (uint32_t z = 0; z < corners; z++)
			{
				for (uint32_t x = 0; x < corners; x++)
				{
					const bool border = x == 0 || z == 0 || x == cells || z == cells;
					positions.emplace_back(static_cast<float>(x), lower && !border ? -1.0f : 0.0f, static_cast<float>(z));
				}
			}
			for (uint32_t z = 0; z < cells; z++)
			{
				for (uint32_t x = 0; x < cells; x++)
				{
					const uint32_t corner = first + z * corners + x;
					// The sides split their cells along different diagonals: in a corner cell, whose ends both have, one edge
					// would else belong to four triangles.
					if (lower)
						indices.insert(indices.end(), { corner, corner + 1, corner + corners + 1, corner, corner + corners + 1, corner + corners });
					else
						indices.insert(indices.end(), { corner, corner + corners, corner + 1, corner + 1, corner + corners, corner + corners + 1 });
				}
			}
		}
		const std::vector<MeshVertexAttributes> attributes(positions.size());
		Submesh submesh;
		submesh.VertexCount = static_cast<uint32_t>(positions.size());
		submesh.LODs.push_back(MeshLOD { 0, static_cast<uint32_t>(indices.size()) });
		std::string error;
		const Ref<Mesh> slab = Mesh::Create(positions, attributes, indices, { submesh }, &error);
		REQUIRE_MESSAGE(slab, error);
		return slab;
	}

}

TEST_SUITE("Perf.Renderer")
{
	TEST_CASE("Loading a terrain of half a million triangles takes milliseconds on its worker")
	{
		// The size of the streaming stress world's terrain, whose load decides how long the world's first view takes to settle
		// (PerfGPU.Streaming.FramesToSettle): checking its indices, its texture density and whether it is closed.
		const Ref<Mesh> terrain = MeshFactory::CreatePlane(1000.0f, 512);
		REQUIRE(terrain);
		const std::vector<uint8_t> cooked = terrain->Serialize();
		Perf::CheckBudgetConfirmed("Perf.Renderer.LoadTerrain512", [&]
		{
			return Perf::Measure("Perf.Renderer.LoadTerrain512", 2, 20, [&]
			{
				std::string error;
				const Ref<Mesh> loaded = Mesh::Deserialize(cooked, &error);
				REQUIRE_MESSAGE(loaded, error);
				REQUIRE_FALSE(loaded->IsClosed());
			}).MedianMs;
		});
	}

	TEST_CASE("Loading a closed mesh of a million triangles takes a fraction of a second: its corners weld by their positions")
	{
		// Only a mesh that may be closed is welded, by a table of its positions: with whole coordinates a hash whose low bits
		// they do not reach fills few of the table's buckets (this case then did not end within ten minutes).
		const std::vector<uint8_t> cooked = CreateSlab(512)->Serialize();
		Perf::CheckBudgetConfirmed("Perf.Renderer.LoadClosedSlab512", [&]
		{
			return Perf::Measure("Perf.Renderer.LoadClosedSlab512", 1, 10, [&]
			{
				std::string error;
				const Ref<Mesh> loaded = Mesh::Deserialize(cooked, &error);
				REQUIRE_MESSAGE(loaded, error);
				REQUIRE(loaded->IsClosed());
			}).MedianMs;
		});
	}
}
