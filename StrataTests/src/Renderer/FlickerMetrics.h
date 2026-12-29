#pragma once

#include "Strata/Renderer/SceneRenderer.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

// The wave's one flicker meter (suite Renderer.FlickerMetrics): how much a sequence's light changes from frame to frame at
// the same world point, beyond a steady drift. Each pixel of the newest frame of a triple is reprojected by depth into the
// two before it, and only where all three frames saw the same surface (depth and normal agree) the second difference of its
// value, relative to its mean, is measured. Statistics are fractions; reports multiply them by 100. Docs/DeveloperGuide.md,
// "GPU tests".
namespace Strata::Tests
{

	// One frame of a measured sequence, read back from a renderer that rendered it with HDROutput and a forced pre-exposure.
	struct FlickerFrame
	{
		uint32_t Width = 0, Height = 0;
		std::vector<float> Value;      // Rec. 709 luminance of the measured image (the HDR target)
		std::vector<float> ViewDepth;  // Meters along the camera's forward axis; 0 where nothing was drawn
		std::vector<glm::vec3> Normal; // World space, unit (the prepass's)
		glm::mat4 ViewProjection;      // The frame's, as rendered (jittered with TAA), camera-relative
		glm::dvec3 CameraPosition;
		glm::vec3 CameraForward;
		std::vector<uint32_t> EntityIDs; // ReadPresentedFrame's: entity handle + 1 (0: nothing drawn)
	};

	struct FlickerResult
	{
		double Mean = 0, P99 = 0;         // Per pixel |d|
		double Blocks = 0, BlocksP99 = 0; // Per 32x32 block |mean d|
		double MeasuredShare = 0;         // Pixels measured over all pixels
		uint32_t Frames = 0;              // Triples averaged
	};

	// HDR, depth, normals; Renderer::ReadTexture.
	FlickerFrame ReadFlickerFrame(SceneRenderer& renderer, const SceneCamera& camera);

	// A frame as the person sees it: Value is the Rec. 709 luminance of the 8-bit output (GetOutputTexture) decoded from sRGB to
	// linear, after tone mapping and FXAA or TAA; depth and normals are the prepass's, as ReadFlickerFrame reads them.
	FlickerFrame ReadDisplayFlickerFrame(SceneRenderer& renderer, const SceneCamera& camera);

	// The same frame as the eye tells its steps apart: Value is the luma of the 8-bit output as it is encoded, 0 to 255, and EntityIDs say
	// what each pixel shows. For PresentedFrames.
	FlickerFrame ReadPresentedFrame(SceneRenderer& renderer, const SceneCamera& camera);

	// The linear Rec. 709 luminance of an 8-bit sRGB-encoded color (ReadDisplayFlickerFrame's Value).
	float GetDisplayLuminance(uint8_t red, uint8_t green, uint8_t blue);

	// a oldest.
	FlickerResult MeasureFlicker(const FlickerFrame& a, const FlickerFrame& b, const FlickerFrame& c, uint32_t blockPixels = 32);

	// A strafe measured as it renders: holds the last three frames only (a 3840x2160 frame is 166 MB here; fourteen would be 2.3 GB)
	// and averages the triples ending at frames firstFrame and later (frames count from 0, the sequence's first Add).
	class FlickerSequence
	{
	public:
		explicit FlickerSequence(uint32_t firstFrame = 3, uint32_t blockPixels = 32);
		void Add(FlickerFrame frame);
		FlickerResult GetResult() const;

	private:
		uint32_t m_FirstFrame = 3;
		uint32_t m_BlockPixels = 32;
		uint32_t m_Added = 0;
		std::deque<FlickerFrame> m_Frames;
		FlickerResult m_Sum;
	};

	// How one material of a sequence changes from frame to frame, in codes of the 8-bit picture (0 to 255).
	struct SurfaceSteadiness
	{
		size_t Pixels = 0;               // That were measured
		double MeanRange = 0;            // Per pixel: the brightest less the darkest it was
		double P99Range = 0;
		double LargestBlock = 0;         // Still views only: the same of the mean of one block of 8x8 pixels (they overlap by half), a patch that jumps, not a pixel's edge
		double MeanSecondDifference = 0; // Per pixel and frame |c - 2b + a|: a steady change scores nothing
		double P99BlockJump = 0;         // The same of the blocks' means, moving views' too: what is left when a texture's own edges average out
	};

	// Frames in a row as they are presented, with whatever anti-aliasing and history run: what a settled picture hides, because it is the
	// mean of a cycle of TAA's offsets (SceneRenderer::GetTemporalJitter: eight). A camera that stands still compares each pixel with itself
	// over all frames. One that moves reprojects each frame into the two before it, as MeasureFlicker does, and a pixel's range is the
	// largest of any three frames; its numbers hold what the reprojection itself does to texture, so compare them with the same path's
	// with the effect off, never with a still view's. All frames are held until they are measured, 24 bytes a pixel: 16 of 1920x1080 are 800 MB.
	class PresentedFrames
	{
	public:
		void Add(FlickerFrame frame);
		// Of the pixels that show one of the entities (their handles + 1): in every frame of a still view, in the newest of three of a moving one.
		SurfaceSteadiness Measure(const std::vector<uint32_t>& entities) const;

	private:
		std::vector<FlickerFrame> m_Frames;
	};

	// Renders 16 frames in a row, two cycles of TAA's offsets, as a window presents them, after 32 that fill its history; `lookFrom` has the
	// camera of each, below 0 before the first that is kept. The renderer has to be ready (nothing pending) and TAA on.
	PresentedFrames RecordPresentedFrames(SceneRenderer& renderer, Scene& scene, const std::function<SceneCamera(int)>& lookFrom);

}
