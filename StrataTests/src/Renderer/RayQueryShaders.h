#pragma once

#include <algorithm>
#include <iterator>
#include <string_view>

namespace Strata::Tests
{

	// The embedded shaders that trace rays (ray queries): they become modules only on devices that have them
	// (GraphicsDeviceInfo::SupportsRayQuery), and whatever uses one has a way without. Each is also named in
	// c_RayQueryEntries of .github/scripts/convert_shaders_to_metal.sh (Renderer.ShaderModules compares the lists).
	constexpr std::string_view c_RayQueryEntries[] = {
		"Debug/TraceRays.comp", // The tests' own rays (GPU.Renderer.AccelerationStructures)
		"Debug/ShadeRays.comp", // SceneRenderOptions::RayTracing's Queries (GPU.SceneRenderer.RayTracing)
		"Debug/ShadeRaysField.comp",
		"Debug/ShadeRaysFieldNear.comp",
		"RayTracing/PathTrace.comp", // SceneRenderOptions::PathTracing (GPU.SceneRenderer.PathTracing)
		"GI/CascadeRays.comp", // Global illumination's traced levels (the GI suites with --gi-rays)
		"GI/CascadeRaysNear.comp",
		"GI/ProbeOriginRays.comp",
		"GI/ProbeOriginRaysNear.comp",
		"GI/ProbeWeightsNearRays.comp",
		"GI/ProbeWeightsRays.comp",
		"Effects/TracedReflections.comp", // Traced reflections (GPU.SceneRenderer.TracedReflections)
		"Effects/TracedReflectionsField.comp",
		"Effects/TracedReflectionsFieldNear.comp",
	};

	inline bool IsRayQueryShader(std::string_view name)
	{
		return std::find(std::begin(c_RayQueryEntries), std::end(c_RayQueryEntries), name) != std::end(c_RayQueryEntries);
	}

}
