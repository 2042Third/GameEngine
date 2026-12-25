#pragma once

namespace Strata::Tests
{

	// The helper process of the test that ray tracing's extensions alone change no picture:
	// `--strata-test-helper=draw-picture <file> [--no-ray-tracing]` draws a small lit scene (sun and lamp shadows, ambient
	// occlusion, temporal anti-aliasing) with nothing that traces rays, and writes the last frame's pixels. Prints whether the
	// device had ray queries. Returns 0, or 1 with the reason on stderr.
	int RunDrawPictureProcess(int argc, char** argv);

}
