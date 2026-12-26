#pragma once

#include "Strata/Renderer/ProxyVisibility.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// What the path-traced view decides without a GPU (Docs/DeveloperGuide.md, "The path-traced view"): what the view leaves out, when
// its picture starts again and how many samples a frame may take. The renderer's part is SceneRendererPathTracing.cpp.
namespace Strata
{

	// What a scene may have that the path-traced view leaves out, in the order it is named. PathTracing::c_Gaps gives each its
	// words: what learns to trace one removes its line there, its value here and its count (SceneRenderer::CountPathTracingGaps).
	enum class PathTracingGap : uint8_t
	{
		Characters = 0, // Skinned meshes beyond the nearest RayTracingCharacters::c_MaxCharacters: rays pass through them
		Refraction, // Glass lets light straight through, neither bent nor blurred
		Blended,    // Alpha-blended surfaces
		Clearcoat,
		OcclusionMaps, // On purpose: they darken by hand what the paths light
		Decals,
		Particles, // With their effects' lights
		Count
	};

	struct PathTracingOptions
	{
		static constexpr uint32_t c_DefaultMaxSamples = 16'384;

		// The frame shows the scene as light paths traced through it from the camera (up to PathTracing::c_MaxBounces bounces with
		// the materials' full reflection), averaged over the frames since anything they depend on changed: a reference picture for
		// tools, never a game's. It needs ray queries (GraphicsDeviceInfo::SupportsRayQuery; ignored without) and is left out of
		// frames with a lighting view. Exposure, tone mapping and the effects after them are the frame's own, metered from the
		// normal picture. A frame without it lets go of everything it held.
		bool Enabled = false;
		// The normal picture is shown and nothing is traced, while the samples taken so far are kept.
		bool ShowNormal = false;
		// GPU time of a frame's samples; 0: one sample a frame.
		float FrameMilliseconds = 0.0f;
		// The picture is finished with this many samples: the frames after show it and trace nothing.
		uint32_t MaxSamples = c_DefaultMaxSamples;
	};

	struct PathTracingStats
	{
		bool Shown = false;            // The frame shows the traced picture (not while the scene is still on its way to the GPU)
		bool Finished = false;         // It has PathTracingOptions::MaxSamples
		bool Failed = false;           // It could not be made (GPU memory, most likely; the log says what): the normal picture is shown
		uint32_t Samples = 0;          // Samples of every pixel the picture averages
		uint32_t MaxSamples = 0;       // PathTracingOptions::MaxSamples
		uint32_t SamplesAdded = 0;     // Those the frame traced
		uint64_t Restarts = 0;         // Times the picture started again since the view opened
		uint64_t Bytes = 0;            // The accumulation's GPU memory
		std::array<uint32_t, static_cast<size_t>(PathTracingGap::Count)> Missing = {}; // How many of each the scene has
	};

	namespace PathTracing
	{

		inline constexpr uint32_t c_MaxBounces = 32;
		inline constexpr uint32_t c_MaxSamplesPerFrame = 64;

		struct GapName
		{
			PathTracingGap Gap;
			const char* Name;
			const char* Plural; // Null for what is named without a number
		};
		// The one list of what the view leaves out.
		inline constexpr std::array<GapName, static_cast<size_t>(PathTracingGap::Count)> c_Gaps = { {
			{ PathTracingGap::Characters, "character mesh beyond the nearest 64", "character meshes beyond the nearest 64" },
			{ PathTracingGap::Refraction, "refraction in glass", nullptr },
			{ PathTracingGap::Blended, "see-through surfaces", nullptr },
			{ PathTracingGap::Clearcoat, "clear coat", nullptr },
			{ PathTracingGap::OcclusionMaps, "occlusion maps (on purpose)", nullptr },
			{ PathTracingGap::Decals, "decal", "decals" },
			{ PathTracingGap::Particles, "particles and their light", nullptr },
		} };

		// "clear coat, 4 decals": what of `missing` is not 0; empty when nothing is missing.
		std::string DescribeMissing(const std::array<uint32_t, static_cast<size_t>(PathTracingGap::Count)>& missing);

		// Everything the light in the picture depends on, compared exactly from one frame to the next: the picture starts again when
		// any of it changed. Not here: the pre-exposure and the camera's jitter, which the samples do not have.
		struct Inputs
		{
			glm::mat4 ViewProjection = glm::mat4(0.0f); // The camera's own, without its position
			glm::vec4 CameraPosition = glm::vec4(0.0f);
			glm::uvec2 Size = glm::uvec2(0);
			uint64_t SceneId = 0;
			uint64_t ProxyVersion = 0;      // RenderScene::GetProxyVersion: what is there (one that goes changes no instance)
			uint64_t InstanceVersion = 0;   // RenderScene::GetInstanceVersion: what stands where
			uint64_t VisibilityVersion = 0;
			ProxyVisibilityFilter Visibility; // The view's own: what it leaves out
			uint64_t TablesVersion = 0;     // RenderSceneGPU::GetTablesVersion: meshes and materials
			uint64_t TexturesVersion = 0;   // RayTracingScene::FollowTextureLevels: the levels rays read
			uint64_t GeometryVersion = 0;   // RayTracingScene::GetGeometryVersion: what rays meet, characters in their poses
			uint64_t LampsVersion = 0;      // Changes with the point, spot and rect lights paths meet
			float RippleTime = 0.0f;        // The scene's time where a material ripples
			// The sky's maps, held so that maps made later cannot take their address.
			std::shared_ptr<const void> Environment;
			glm::vec4 SunDirection = glm::vec4(0.0f);
			glm::vec4 SunColor = glm::vec4(0.0f);
			glm::vec4 Ambient = glm::vec4(0.0f);
			glm::vec4 EnvironmentParams = glm::vec4(0.0f);
			glm::vec4 Background = glm::vec4(0.0f);    // The clear color, w: its kind
			glm::vec4 Details = glm::vec4(0.0f);       // The sky's blur, the sun's tangent and lobe, the texture levels' fade
			glm::vec4 SunDiskDirection = glm::vec4(0.0f);
			glm::vec4 SunDiskColor = glm::vec4(0.0f);
			// The outdoor air: FrameConstants' fog and haze, and the rooms it does not enter.
			glm::vec4 FogDensity = glm::vec4(0.0f);
			glm::vec4 FogColor = glm::vec4(0.0f);
			glm::vec4 FogLight = glm::vec4(0.0f);
			glm::vec4 FogParams = glm::vec4(0.0f);
			std::vector<glm::vec4> Rooms;
			uint32_t Flags = 0;                        // ST_PATH_*

			bool operator==(const Inputs&) const = default;
		};

		// The picture's samples: numbered from 0 since it started, each taken once, in order. A sample's number is its seed, so the
		// picture of the first N does not depend on how the frames shared them.
		class Progress
		{
		public:
			// Starts again when `inputs` differ from the latest frame's, or when `changed` says so for what they do not hold (a
			// change of the frame itself). Returns whether it did.
			bool Follow(const Inputs& inputs, bool changed);
			// The next `count` samples: the number of the first.
			uint32_t Take(uint32_t count);

			uint32_t GetSamples() const { return m_Samples; }
			uint64_t GetRestarts() const { return m_Restarts; }
		private:
			Inputs m_Inputs;
			bool m_Started = false;
			uint32_t m_Samples = 0;
			uint64_t m_Restarts = 0;
		};

		// How many samples a frame may take: as many as fit into its time, by what the latest measured one took. Measurements come
		// back frames later (GPUPassTimer), so the count grows at most twofold a frame; until the first one it is a sample a frame,
		// which is also all a device without timestamps takes.
		class Budget
		{
		public:
			// For a frame that may take `milliseconds` (0 or less: a single sample) with `remaining` samples to go.
			uint32_t Choose(float milliseconds, uint32_t remaining) const;
			// The frame with the timer record `record` (GPUTimerRecord::Slot) traced `samples`.
			void Record(uint64_t record, uint32_t samples);
			// The GPU took `milliseconds` for the frame's samples; frames that were not recorded are ignored.
			void Measure(uint64_t record, float milliseconds);

			float GetSampleMilliseconds() const { return m_SampleMilliseconds; } // 0: not known yet
		private:
			struct Frame
			{
				uint64_t Record = 0;
				uint32_t Samples = 0; // 0: none, or measured
			};
			std::array<Frame, 8> m_Frames; // The latest, more than the GPU is ever behind
			size_t m_NextFrame = 0;
			uint32_t m_LatestSamples = 0;
			float m_SampleMilliseconds = 0.0f;
		};

	}

}
