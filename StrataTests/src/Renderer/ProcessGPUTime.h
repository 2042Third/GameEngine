#pragma once

#include <optional>

// The GPU time this process's own work took, as the operating system's GPU scheduler counts it. GPU timestamps
// (GPUPassTimer) count the time that passes, and with it whatever other programs ran on the GPU between two of them: beside
// other GPU suites (ctest -j 4) a stage of 16 ms read 236 and 586 ms.
namespace Strata::Tests
{

	// The milliseconds of GPU time this process has used since it started, on every engine of every adapter together. None where
	// the system does not tell (Windows only) or before the process used a GPU.
	std::optional<double> ReadProcessGPUMilliseconds();

	// The GPU time a stage can have taken itself: its timestamps' `stageMs`, or, when less, the time this process used from before
	// the stage until after it (`usedMs`, a difference of ReadProcessGPUMilliseconds), as the rest was other programs'. A count
	// that saw no work at all (none, or 0) says nothing: `stageMs`.
	double GetOwnStageMilliseconds(double stageMs, std::optional<double> usedMs);

}
