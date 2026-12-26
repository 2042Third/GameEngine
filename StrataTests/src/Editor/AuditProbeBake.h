#pragma once

#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Scene/Entity.h"

#include <cstdint>
#include <vector>

// The audit rooms' fitted probes (GIScenes' AuditRoom::Probe), baked as the editor bakes them.
namespace Strata::Tests
{

	struct AuditBake
	{
		uint32_t Bakes = 0;
		std::vector<float> Changes; // What each bake changed from the one before (ProbeBake::CompareCaptures): the last under 1%
	};

	// What lighting.bakeProbes {untilSettled} (the Inspector's Bake, Fit to Room) does for one probe (EditorLightingCommands.cpp):
	// from a black capture, six views from its place, rendered by a renderer of SceneRendererSpecification::ForBake at
	// ProbeBake::ChoosePreExposure until nothing is pending, put together into its equirectangular capture
	// (ProbeBake::AssembleEquirect), with the room's light by place (ProbeBake::ComputeRoomLight); again, each
	// bake seeing the capture before it, until ProbeBake::JudgeSettling ends it.
	// A bake that does not settle fails the test. (Bakes that began with the room lit by the open
	// sky, three of them until 0.11, were far from settled: Room 1's walls read twice their light after the third.)
	AuditBake BakeProbe(Scene& scene, SceneTestAssets& assets, Entity probe);

}
