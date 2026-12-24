#pragma once

#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Scene/Entity.h"

#include <cstdint>

// The audit rooms' fitted probes (GIScenes' AuditRoom::Probe), baked as the editor bakes them.
namespace Strata::Tests
{

	// Bake 2 is within 0.02 EV of the result, bakes 3-4 change nothing (the plan's critique).
	constexpr uint32_t c_AuditBakes = 3;

	// What lighting.bakeProbes does for one probe (EditorLightingCommands.cpp): six views from its place, rendered by a renderer
	// of SceneRendererSpecification::ForBake at ProbeBake::ChoosePreExposure until nothing is pending, put together into its
	// equirectangular capture (ProbeBake::AssembleEquirect); `bakes` times, each seeing the capture before it.
	void BakeProbe(Scene& scene, SceneTestAssets& assets, Entity probe, uint32_t bakes);

}
