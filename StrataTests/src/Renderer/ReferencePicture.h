#pragma once

#include "Renderer/TriangleTracer.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// The triangle tracer's light as pictures (Docs/DeveloperGuide.md, "Global illumination": Measures and references): what a camera
// sees of it per pixel, the renderer's light beside it and the difference of the two, on one labelled sheet a scene. The sheets
// are made by the suite ReferencePictures, which only Tools/ReferencePictures.py runs.
namespace Strata::Tests
{

	// What a pixel of a picture shows.
	enum class PictureSurface : uint8_t
	{
		None = 0, // The sky, or nothing
		Lamp,     // A surface that reflects nothing (an unlit emitter): no light on it is measured
		Diffuse
	};

	// The first surface each pixel's camera ray meets (through the pixel's center, rows top first), as the renderer draws it: faces
	// met from behind are passed, unless their material is double-sided.
	struct PictureSurfaces
	{
		glm::uvec2 Size { 0 };
		std::vector<PictureSurface> Kinds;
		std::vector<TracePoint> Points;  // On the surface, facing the camera
		std::vector<glm::vec3> Albedos;
	};
	PictureSurfaces FindPictureSurfaces(const TriangleTracer& tracer, const SceneCamera& camera, const glm::uvec2& size);

	// E / pi (RGB, nits: TriangleTracer::Trace) at every diffuse pixel, 0 at the others.
	struct ReferencePicture
	{
		std::vector<glm::vec3> Values;
		uint32_t Paths = 0;   // Per pixel, before the averaging
		float Noise = 0.0f;   // The median |log2| the pixels are off by because their paths are few, from two halves of the paths
		double Seconds = 0.0; // The tracing took
	};
	// Traces every diffuse pixel with every bounce: half of `paths` as TraceAll with `seed` does (pixel i seeded with seed + i),
	// half with seed + c_SecondHalfSeed; then averages each pixel with its neighbors on the same surface (AverageOnSurface).
	constexpr uint64_t c_SecondHalfSeed = 1ull << 32;
	ReferencePicture TraceReferencePicture(const TriangleTracer& tracer, const PictureSurfaces& surfaces, uint32_t paths, uint32_t averageRadius,
		uint64_t seed = 1);
	// Each diffuse pixel's mean over the diffuse pixels within `radius` pixels of it (a square) that show the same surface: a normal
	// within 14 degrees and a point within 1 cm of its plane. Radius 0 changes nothing.
	std::vector<glm::vec3> AverageOnSurface(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, uint32_t radius);

	// A light (nits) as an sRGB color: linear up to `white`, clipped above it, no tone curve.
	glm::u8vec3 GetLightColor(const glm::vec3& value, float white);
	// The luminance (nits, two significant digits) shown as white for a picture: its diffuse pixels' 98th percentile.
	float ChooseWhite(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values);

	// The difference map's color of renderer / reference: white where they are equal, bluer the darker the renderer is and redder the
	// brighter, evenly in log2 up to c_DifferenceStops stops either way and the end colors beyond (and for no light at all).
	constexpr float c_DifferenceStops = 2.0f;
	glm::u8vec3 GetDifferenceColor(float ratio);

	// How far a picture is from its reference over the pixels compared.
	struct DifferenceStatistics
	{
		size_t Count = 0;
		float MedianRatio = 0.0f;
		float MedianAbsLog2 = 0.0f;
		float Within125 = 0.0f; // The share within 1.25 times either way
	};
	DifferenceStatistics GetDifferenceStatistics(const std::vector<float>& ratios);

	// One scene's sheet.
	struct ReferenceScene
	{
		std::string Name;       // Of its files: <Name>.png, and its pictures alone in <Name>/
		std::string Title;
		std::string CameraText; // Where the camera stands and looks
		std::string Notes;      // What to know when looking at it
		SceneCamera Camera;     // For an image of GetReferencePictureSettings().Size
		uint32_t Paths = 128;   // Per pixel, unless the run asks for another count
		float PreExposure = 1.0f / 8192.0f; // Of the renderer's HDR image: keeps the scene's light within its half floats
	};
	// What a run asked for: Tools/ReferencePictures.py sets the environment variables named here.
	struct ReferencePictureSettings
	{
		std::filesystem::path Directory; // STRATA_REFERENCE_PICTURES_DIR; a private temporary folder without it
		glm::uvec2 Size { 480, 270 };    // STRATA_REFERENCE_PICTURES_SIZE, <width>x<height>
		uint32_t Paths = 0;              // STRATA_REFERENCE_PICTURES_PATHS; 0: the scene's own
	};
	const ReferencePictureSettings& GetReferencePictureSettings();
	// Traces the scene's reference, renders its gi view with GI at High (settled, as the GI's cases do) and its diffuse light without
	// GI, and writes the sheet. Needs the caller's GPUContext; fails the test case when something cannot be made.
	void WriteReferencePictures(Scene& scene, const ReferenceScene& pictures);

}
