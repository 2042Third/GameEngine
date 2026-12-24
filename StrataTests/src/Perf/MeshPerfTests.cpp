#include <doctest/doctest.h>

#include "Perf/PerfUtils.h"

#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshFactory.h"

#include <cstdint>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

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
}
