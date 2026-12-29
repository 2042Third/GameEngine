# Runs StrataShaderTool on a module in a folder whose name no single Windows code page holds: a repository or a build
# folder may have any name. Run as a script:
# cmake -DTOOL=<StrataShaderTool> -DMODULE=<a .raw.spv of the build> -DWORK=<empty folder> -P ShaderToolPaths.cmake

cmake_minimum_required(VERSION 3.25)

foreach(required TOOL MODULE WORK)
	if("${${required}}" STREQUAL "")
		message(FATAL_ERROR "ShaderToolPaths.cmake needs -D${required}=...")
	endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
set(folder "${WORK}/Größe Ω 形")
file(MAKE_DIRECTORY "${folder}")
file(COPY_FILE "${MODULE}" "${folder}/入力.raw.spv")
execute_process(COMMAND "${TOOL}" --input "${folder}/入力.raw.spv" --spirv "${folder}/出力.spv" --header "${folder}/出力.h"
	--variable g_Test --name Test.vert RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "StrataShaderTool failed (${result}): ${output}")
endif()
foreach(written "出力.spv" "出力.h")
	if(NOT EXISTS "${folder}/${written}")
		message(FATAL_ERROR "StrataShaderTool wrote no ${written}: ${output}")
	endif()
endforeach()
file(REMOVE_RECURSE "${WORK}")
