#pragma once

namespace Strata::Tests
{

	// Whether the thread that writes this process's hang report (STRATA_TEST_STACKS_AFTER) runs.
	bool IsHangWatched();

	// Whether this process has written its hang report (STRATA_TEST_STACKS_AFTER) out, whole.
	bool IsHangReported();

}
