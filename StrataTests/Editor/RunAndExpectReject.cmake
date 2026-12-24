# Checks RunAndExpect.cmake's rejected texts (REJECT): a program that prints one fails the run and the failure names it, and
# one that prints none of them passes.
#
# cmake -DRUN_AND_EXPECT=<path of RunAndExpect.cmake> -P RunAndExpectReject.cmake

if(NOT DEFINED RUN_AND_EXPECT OR NOT EXISTS "${RUN_AND_EXPECT}")
	message(FATAL_ERROR "RunAndExpectReject: RUN_AND_EXPECT must name RunAndExpect.cmake")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${CMAKE_COMMAND}" "-DARGUMENTS=-E|echo|one two" "-DREJECT=three|two"
	-P "${RUN_AND_EXPECT}" OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
if(result EQUAL 0)
	message(FATAL_ERROR "RunAndExpectReject: a program that printed a rejected text passed")
endif()
# CMake wraps the message's lines where it likes, so the words are looked for with any white space between them.
if(NOT output MATCHES "printed[ \t\r\n]+'two'")
	message(FATAL_ERROR "RunAndExpectReject: the failure does not name the text:\n${output}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${CMAKE_COMMAND}" "-DARGUMENTS=-E|echo|one two" "-DEXPECT=one|two" "-DREJECT=three|four"
	-P "${RUN_AND_EXPECT}" OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "RunAndExpectReject: a program that printed no rejected text failed:\n${output}")
endif()
message("RunAndExpectReject: a rejected text fails the run, others do not")
