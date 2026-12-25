#pragma once

#include "Renderer/GIScenes.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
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
		Diffuse,
		LeftOut   // A diffuse surface whose light cannot be compared: the renderer drew another surface there (ReadPictureView)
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

	// A light (nits) as an sRGB color: linear up to `white`, each channel clipped above it, no tone curve; what is no number is black.
	glm::u8vec3 GetLightColor(const glm::vec3& value, float white);
	// The light (nits, two significant digits) shown as white for a picture: the 98th percentile of its diffuse pixels' brightest
	// channels. Of their luminances it would clip colored light far below it (a blue sky's blue) and turn it pale.
	float ChooseWhite(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values);
	// The share of the diffuse pixels a picture clips: a channel is brighter than `white`.
	float GetClippedShare(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, float white);

	// The difference map's color of renderer / reference: white where they are equal, bluer the darker the renderer is and redder the
	// brighter, evenly in log2 up to c_DifferenceStops stops either way and the end colors beyond (no light at all, and what is no
	// number, take the darkest).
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

	// A renderer's picture against the reference: the difference map and the statistics of values / references (their luminances)
	// over the diffuse pixels where the reference found light. The other pixels take a mark (GetMarkColor).
	struct PictureDifference
	{
		std::vector<glm::u8vec3> Pixels;
		DifferenceStatistics Statistics;
	};
	PictureDifference ComparePictures(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, const std::vector<glm::vec3>& references);
	// The diagonal stripes of a pixel that shows no measured light: gray for the sky or nothing, amber for a lamp's own face, purple
	// for a surface left out of the comparison.
	glm::u8vec3 GetMarkColor(PictureSurface kind, size_t pixel, uint32_t width);

	// A settled view's light (nits) at the diffuse pixels.
	struct PictureView
	{
		std::vector<glm::vec3> Values;
		size_t Apart = 0;     // Pixels where the renderer drew another surface than the ray met (silhouettes, a coarser mesh level)
		size_t NonFinite = 0; // Pixels whose value is no number: a fault of the renderer
	};
	// Reads the view's image (of the surfaces' size) without its pre-exposure. The pixels counted above become LeftOut.
	PictureView ReadPictureView(const MeasuredView& view, PictureSurfaces& surfaces);

	// What a run asked for: Tools/ReferencePictures.py sets the environment variables named here.
	struct ReferencePictureSettings
	{
		std::filesystem::path Directory; // STRATA_REFERENCE_PICTURES_DIR; empty: a private temporary folder
		glm::uvec2 Size { 0 };           // STRATA_REFERENCE_PICTURES_SIZE, <width>x<height>; 0: each scene's own
		uint32_t Paths = 0;              // STRATA_REFERENCE_PICTURES_PATHS; 0: each scene's own
		GlobalIlluminationLevel Level = GlobalIlluminationLevel::High; // STRATA_REFERENCE_PICTURES_LEVEL, a level's name but Off
	};
	// The variables' values as settings (empty: not set); none when one is malformed.
	std::optional<ReferencePictureSettings> ParseReferencePictureSettings(std::string_view directory, std::string_view size, std::string_view paths,
		std::string_view level);

	// One scene's sheet.
	struct ReferenceScene
	{
		std::filesystem::path Directory;
		std::string Name;       // Of its files: <Name>.png, and its pictures alone in <Name>/
		glm::uvec2 Size { 0 };  // Of a picture
		uint32_t Paths = 0;     // Per pixel
		GlobalIlluminationLevel Level = GlobalIlluminationLevel::High; // The renderer's GI beside the reference
		std::string Title;
		std::string CameraText; // Where the camera stands and looks
		std::string Notes;      // What to know when looking at it
		SceneCamera Camera;     // For an image of Size
		float PreExposure = 1.0f / 8192.0f; // Of the renderer's HDR image: keeps the scene's light within its half floats
	};
	// A scene of the suite ReferencePictures with its size and paths and GI at High, unless the environment asks for others; fails the test case
	// when the environment's settings are malformed.
	ReferenceScene MakeReferenceScene(const std::string& name, const glm::uvec2& size, uint32_t paths);

	struct ReferenceDifferences
	{
		DifferenceStatistics GI; // At ReferenceScene::Level
		DifferenceStatistics GIOff;
	};
	// Traces the scene's reference, renders its gi view with GI at the scene's level (settled, as the GI's cases do) and its diffuse light without
	// GI, and writes the sheet. Needs the caller's GPUContext; fails the test case when something cannot be made. Leaves the scene
	// with its GI off.
	ReferenceDifferences WriteReferencePictures(Scene& scene, const ReferenceScene& pictures);

}
