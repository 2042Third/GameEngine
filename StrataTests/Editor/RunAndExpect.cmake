# Runs a program and checks its outcome: the exit code must be 0, the output (stdout and stderr) must contain every
# expected text and none of the rejected ones, every expected path must exist afterwards and no rejected one, and with
# MIN_SECONDS the run must have taken at least that many seconds (whole seconds of the clock, so leave a second of margin). With TIMEOUT_SECONDS the
# program is stopped and the run fails once it has run that many seconds of the clock: the bound of a run that waits for a
# condition (an editor's command script with --quit-after-commands), never a count of frames, which the slowest machines CI
# runs on do not reach in time.
#
# cmake -DPROGRAM=<executable> [-DARGUMENTS=<arg>|<arg>|...] [-DEXPECT=<text>|<text>|...] [-DEXPECT_PATHS=<path>|...]
#       [-DREJECT=<text>|<text>|...] [-DREJECT_PATHS=<path>|...] [-DWORKING_DIRECTORY=<dir>] [-DMIN_SECONDS=<seconds>] [-DTIMEOUT_SECONDS=<seconds>]
#       -P RunAndExpect.cmake
# Arguments, expected and rejected texts and paths are separated by '|'.

if(NOT DEFINED PROGRAM OR PROGRAM STREQUAL "")
	message(FATAL_ERROR "RunAndExpect: PROGRAM is required")
endif()
string(REPLACE "|" ";" arguments "${ARGUMENTS}")
string(REPLACE "|" ";" expectations "${EXPECT}")
string(REPLACE "|" ";" rejections "${REJECT}")
string(REPLACE "|" ";" expectedPaths "${EXPECT_PATHS}")
string(REPLACE "|" ";" rejectedPaths "${REJECT_PATHS}")
if(NOT WORKING_DIRECTORY)
	get_filename_component(WORKING_DIRECTORY "${PROGRAM}" DIRECTORY)
endif()

set(timeout "")
if(DEFINED TIMEOUT_SECONDS)
	if(NOT TIMEOUT_SECONDS MATCHES "^[1-9][0-9]*$")
		message(FATAL_ERROR "RunAndExpect: TIMEOUT_SECONDS must be a positive whole number of seconds, not '${TIMEOUT_SECONDS}'")
	endif()
	set(timeout TIMEOUT "${TIMEOUT_SECONDS}")
endif()

string(TIMESTAMP started "%s" UTC)
execute_process(COMMAND "${PROGRAM}" ${arguments} WORKING_DIRECTORY "${WORKING_DIRECTORY}" ${timeout}
	OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
string(TIMESTAMP finished "%s" UTC)
message("${output}")
if(NOT result EQUAL 0)
	# A stop at the bound is the one result execute_process names "Process terminated due to timeout". Its other texts are a
	# program that could not be started or that an exception ended (a crash): failures, but no runs past the bound.
	if(DEFINED TIMEOUT_SECONDS AND result MATCHES "timeout")
		message(FATAL_ERROR "RunAndExpect: '${PROGRAM}' did not finish within ${TIMEOUT_SECONDS} s and was stopped (${result})")
	endif()
	message(FATAL_ERROR "RunAndExpect: '${PROGRAM}' failed (${result})")
endif()
if(DEFINED MIN_SECONDS)
	math(EXPR seconds "${finished} - ${started}")
	if(seconds LESS MIN_SECONDS)
		message(FATAL_ERROR "RunAndExpect: '${PROGRAM}' finished after ${seconds} s, sooner than ${MIN_SECONDS} s")
	endif()
endif()
foreach(expected IN LISTS expectations)
	string(FIND "${output}" "${expected}" position)
	if(position EQUAL -1)
		message(FATAL_ERROR "RunAndExpect: '${PROGRAM}' did not print '${expected}'")
	endif()
endforeach()
foreach(rejected IN LISTS rejections)
	string(FIND "${output}" "${rejected}" position)
	if(NOT position EQUAL -1)
		message(FATAL_ERROR "RunAndExpect: '${PROGRAM}' printed '${rejected}'")
	endif()
endforeach()
foreach(expectedPath IN LISTS expectedPaths)
	if(NOT EXISTS "${expectedPath}")
		message(FATAL_ERROR "RunAndExpect: '${PROGRAM}' left no '${expectedPath}'")
	endif()
endforeach()
foreach(rejectedPath IN LISTS rejectedPaths)
	if(EXISTS "${rejectedPath}")
		message(FATAL_ERROR "RunAndExpect: '${PROGRAM}' left '${rejectedPath}'")
	endif()
endforeach()
