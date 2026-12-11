#pragma once

#include <Strata/Core/JobSystem.h>
#include <Strata/Renderer/SceneRenderer.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;
	class Texture;

	// What lighting.bakeProbes renders a reflection probe's capture with (EditorLightingCommands.cpp): six square views from the
	// probe's position, read back as HDR and put together into an equirectangular image (Include/IBL.slang's mapping, which the
	// renderer's probes read), written as a Radiance .hdr file.
	namespace ProbeBake
	{

		constexpr uint32_t c_FaceSize = 256;       // The largest probe cubes (RendererQualitySettings::ReflectionProbeResolution)
		constexpr uint32_t c_CaptureWidth = 1024;  // The equirectangular image keeps the faces' detail
		constexpr uint32_t c_CaptureHeight = 512;
		constexpr float c_Near = 0.05f;            // Meters
		constexpr float c_Far = 20000.0f;          // A world's extent (WorldData::c_SupportedExtent)

		// The view of face `face` (+X, -X, +Y, -Y, +Z, -Z) of a probe at `position`: 90 degrees, square, looking along the axis.
		SceneCamera GetFaceCamera(const glm::vec3& position, uint32_t face);

		// The equirectangular image (c_CaptureWidth x c_CaptureHeight linear RGB floats, rows top first) of six faces rendered with
		// GetFaceCamera (each c_FaceSize x c_FaceSize RGB floats, rows top first), each value times `scale` (the inverse of the
		// pre-exposure they were rendered with): every texel's direction is looked up, bilinearly, in the face it lies in.
		std::vector<float> AssembleEquirect(const std::array<std::vector<float>, 6>& faces, float scale);

		// The pre-exposure a bake renders with: a power of two that brings the scene's brightest directional light's illuminance
		// (lux) to about 1, so sunlit surfaces stay well within half floats (1 for scenes lit by less).
		float ChoosePreExposure(Scene& scene);

		// What a bake until settled compares between two bakes of a probe (lighting.bakeProbes {untilSettled}): the capture's
		// luminance (Rec. 709 of linear RGB, nits) averaged over blocks, c_SummaryWidth x c_SummaryHeight of them, rows top
		// first. An image of another size gives zeros.
		constexpr uint32_t c_SummaryWidth = 64;
		constexpr uint32_t c_SummaryHeight = 32;
		std::vector<float> SummarizeLuminance(const std::vector<float>& image);
		// Blocks darker than this share of the picture's mean count as that dark (CompareCaptures): noise in the near black does
		// not keep a bake going.
		constexpr float c_DimBlockShare = 0.01f;
		// How much a capture changed from `previous` to `next` (summaries), as a viewer sees it: each block's change relative to
		// its luminance (the larger of the two, at least c_DimBlockShare of the picture's mean), averaged over the sphere by the
		// solid angle its row covers. A window or a doorway's bright, unchanging view outdoors does not dilute the change of the
		// room's surfaces. 0 for two black images, 1 when a summary has another size.
		float CompareCaptures(const std::vector<float>& previous, const std::vector<float>& next);

		// A bake until settled stops once no probe's capture changed by c_SettledChange from the bake before (at least two
		// bakes), or after c_MaxSettleBakes rendered bakes without settling.
		constexpr float c_SettledChange = 0.01f;
		constexpr uint32_t c_MaxSettleBakes = 8;
		enum class SettleState : uint8_t
		{
			Continue = 0,
			Settled,
			GaveUp, // c_MaxSettleBakes bakes and the captures still change
		};
		// `changes`: from the second bake on, the largest change of a capture from the bake before (one fewer than `bakes`).
		SettleState JudgeSettling(std::span<const float> changes, uint32_t bakes);

		// A capture held in memory (a bake until settled's, which lights the session's next bake; ReflectionProbeCaptureOverride):
		// the equirectangular image (c_CaptureWidth x c_CaptureHeight linear RGB floats, as AssembleEquirect gives it) as an
		// RGBA16F texture of one level, its GPU texture made on the main thread (Texture::FinalizeOnMainThread). Any thread; null
		// with the reason for an image of another size.
		Ref<Texture> CreateMemoryCapture(const std::vector<float>& image, std::string* outError = nullptr);
		// The capture a bake until settled starts its probes from: black, a few texels.
		Ref<Texture> CreateBlackCapture();

		// The probes bakes of lighting.bakeProbes hold while they run (main thread): the Inspector shows a bake's progress, and
		// a second bake of a probe being baked is refused (its result would be overwritten, its files left behind).
		struct BakeProgress
		{
			uint32_t Bake = 1;     // The bake under way, from 1
			uint32_t MaxBakes = 1; // 1 for a single bake, c_MaxSettleBakes for a bake until settled
		};
		std::optional<BakeProgress> FindRunningBake(const UUID& probe);

		// Holds its probes as running (FindRunningBake) for its life.
		class RunningBake
		{
		public:
			RunningBake(std::vector<UUID> probes, uint32_t maxBakes);
			~RunningBake();
			RunningBake(const RunningBake&) = delete;
			RunningBake& operator=(const RunningBake&) = delete;

			void SetBake(uint32_t bake);

		private:
			std::vector<UUID> m_Probes;
		};

		// Removes a bake's staging folder on an I/O job once `writer`, the job writing the bake's files into it, and `reader`, the
		// import's copy reading them (EditorAssetManager's ImportExternal), have completed (either may be none). Run beside them
		// on another I/O thread, the removal could come before the folder is made and leave it behind, delete files while they
		// are written, or take them from a copy still reading them.
		JobHandle RemoveStaging(const std::filesystem::path& directory, const JobHandle& writer, const JobHandle& reader);

	}

}
