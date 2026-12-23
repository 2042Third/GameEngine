# Copies the sample projects next to the executables, in script mode at build time (the StrataSamples target in
# StrataEditor/CMakeLists.txt), where the editor offers them (project.samples, the launcher's Open Sample):
#
#   cmake -DSOURCE=<repository>/Samples -DDESTINATION=<bin>/Samples -P StrataCopySamples.cmake
#
# The StrataPresets target copies the editor's presets (<repository>/Presets, the effect presets and their flipbooks) the
# same way, to <bin>/Presets, and StrataBlenderScripts the scripts for Blender (<repository>/Blender) to <bin>/Blender.
#
# The copy holds what the samples' checkout holds: local editor data (.strata, from opening a sample in place) is left
# out, and so is what Python compiled (__pycache__). Only changed files are copied, and files no longer in the source are
# removed, so builds keep the copy in sync without rewriting it.

# Script mode starts without the project's policies: CMake 3.x would read if(... IN_LIST ...) with the old meaning.
cmake_minimum_required(VERSION 3.25)

if(NOT SOURCE OR NOT DESTINATION)
	message(FATAL_ERROR "StrataCopySamples.cmake needs -DSOURCE=<samples> and -DDESTINATION=<directory>")
endif()

file(GLOB_RECURSE sourceFiles LIST_DIRECTORIES false RELATIVE "${SOURCE}" "${SOURCE}/*")
list(FILTER sourceFiles EXCLUDE REGEX "(^|/)(\\.strata|__pycache__)(/|$)")
foreach(file IN LISTS sourceFiles)
	get_filename_component(directory "${DESTINATION}/${file}" DIRECTORY)
	file(MAKE_DIRECTORY "${directory}")
	file(COPY_FILE "${SOURCE}/${file}" "${DESTINATION}/${file}" ONLY_IF_DIFFERENT)
endforeach()

file(GLOB_RECURSE copiedFiles LIST_DIRECTORIES false RELATIVE "${DESTINATION}" "${DESTINATION}/*")
foreach(file IN LISTS copiedFiles)
	if(NOT file IN_LIST sourceFiles)
		file(REMOVE "${DESTINATION}/${file}")
	endif()
endforeach()
