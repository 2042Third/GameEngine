#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class Scene;

	// A point light that no component holds: modules above the renderer (an effect's Light module) give the scene's lights
	// these every frame, where the scene draws them now (between fixed steps, as the scene draws its entities). RenderLights
	// keeps a record per light beside the component lights' (the same change log, culling and clusters), so they shade
	// everything a point light shades. Lights that cast shadows take the local shadows' slots like any light, ranked by their
	// SteadyIntensity and kept by their Key with the same hysteresis: a key must stay the same for as long as its light exists
	// (an effect instance and its emitter), and differ from every other light's of the scene.
	struct TransientLight
	{
		uint64_t Key = 0;                         // In [1, TransientLightRegistry::c_KeyLimit): others are dropped
		glm::vec3 Position = glm::vec3(0.0f);     // World space, meters
		glm::vec3 Color = glm::vec3(1.0f);        // Linear
		float Intensity = 0.0f;                   // Candela; 0 lights nothing (the light is not drawn)
		// Candela without what changes from frame to frame (a flicker), for ranking the light for a shadow slot: a flicker
		// that ranked it would trade slots between lights near the cut (their shadows would fade in and out). 0: Intensity.
		float SteadyIntensity = 0.0f;
		float Range = 10.0f;                      // Meters
		float SourceRadius = 0.0f;                // Meters (PointLightComponent::SourceRadius)
		bool CastShadows = false;
		float ShadowBias = 1.0f;                  // PointLightComponent's ShadowBias, ShadowNormalBias, ShadowFilterRadius
		float ShadowNormalBias = 1.5f;
		float ShadowFilterRadius = 1.5f;

		bool operator==(const TransientLight&) const = default;
	};

	// Gives the transient lights of a scene (appends them to `outLights`). Called on the main thread whenever the scene's render
	// scene syncs (once per rendered frame and renderer), so it must be cheap and must not change the scene.
	using TransientLightSource = std::function<void(const Scene& scene, std::vector<TransientLight>& outLights)>;

	// The sources of transient lights. Modules register theirs in their registration function (the composition root runs them
	// before any scene renders): the renderer reaches the lights of a module above it through this registry and never through
	// the module's headers (the layers of StrataTests/Architecture/Layers.json). Main thread only.
	class TransientLightRegistry
	{
	public:
		// The most transient lights a scene draws at once (RenderLights keeps those nearest the scene's view: RenderLights::SetFocus).
		static constexpr uint32_t c_MaxLightsPerScene = 64;
		// Keys are below it (RenderLights::GetShadowKey keeps a bit of its own).
		static constexpr uint64_t c_KeyLimit = uint64_t(1) << 63;

		struct Entry
		{
			std::string Name;
			TransientLightSource Source;
		};

		// Adds a source, or replaces the one registered under the same name. False (nothing changes) for an empty name or source.
		static bool Register(std::string name, TransientLightSource source);
		// Removes a source (tests register sources of their own and remove them). False when no source has the name.
		static bool Unregister(std::string_view name);
		static const std::vector<Entry>& GetAll();

		// Every source's lights for the scene, sorted by key, without those whose key is 0 or not below c_KeyLimit (a key given
		// twice, a source's mistake, keeps one of its lights). Not capped: RenderLights keeps c_MaxLightsPerScene of them.
		static void Gather(const Scene& scene, std::vector<TransientLight>& outLights);
	};

}
