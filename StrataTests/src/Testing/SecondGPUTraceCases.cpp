#include <doctest/doctest.h>

#include <stdexcept>

// Cases with known results, a failure and an exception among them, for the CTest StrataTools.SecondGPUTrace: Tools/SecondGPU.py
// trace runs them (--no-skip) and checks that it reads each as it is from what STRATA_TEST_TRACE=results prints
// (TestCrashReporter.cpp). They are no tests of their own, so every other run skips them. A change here changes c_TracedCases
// there.
namespace
{

	// Volatile, so that no compiler finds the code after a throw unreachable.
	volatile bool s_DeviceLost = true;

	int ThrowDeviceLost()
	{
		if (s_DeviceLost)
			throw std::runtime_error("the device is lost");
		return 1;
	}

}

TEST_SUITE("Testing.SecondGPUTrace")
{
	TEST_CASE("passes" * doctest::skip())
	{
		const int width = 1;
		CHECK(width == 1);
	}

	TEST_CASE("says what the device lacks" * doctest::skip())
	{
		MESSAGE("skipped: no ray tracing");
	}

	TEST_CASE("fails, twice" * doctest::skip())
	{
		const int width = 1;
		const int height = 3;
		INFO("the frame of\ntwo lines");
		CAPTURE(height);
		CHECK(width == 2);
		FAIL_CHECK("the second failure");
	}

	TEST_CASE("left out, by a name with a comma and a back\\slash" * doctest::skip())
	{
		FAIL("--test-case-exclude does not leave this case out");
	}

	TEST_CASE("throws" * doctest::skip())
	{
		INFO("in the frame");
		if (s_DeviceLost)
			throw std::runtime_error("the device is lost");
	}

	TEST_CASE("compares what throws" * doctest::skip())
	{
		CHECK(ThrowDeviceLost() == 1);
	}

	TEST_CASE("runs after the others" * doctest::skip())
	{
		const int width = 2;
		CHECK(width == 2);
	}
}
