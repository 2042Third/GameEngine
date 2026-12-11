#pragma once

#include <Strata/Core/JobSystem.h>
#include <Strata/Renderer/SceneRenderer.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;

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
		// How much a capture changed from `previous` to `next` (summaries): the blocks' absolute differences over their
		// luminance (the larger of the two), each weighted by the solid angle its row covers. 0 for two black images, 1 when a
		// summary has another size.
		float CompareCaptures(const std::vector<float>& previous, const std::vector<float>& next);

		// Removes a bake's staging folder on an I/O job once `writer`, the job writing the bake's files into it, and `reader`, the
		// import's copy reading them (EditorAssetManager's ImportExternal), have completed (either may be none). Run beside them
		// on another I/O thread, the removal could come before the folder is made and leave it behind, delete files while they
		// are written, or take them from a copy still reading them.
		JobHandle RemoveStaging(const std::filesystem::path& directory, const JobHandle& writer, const JobHandle& reader);

	}

}
