# Checks that every shader command of a Visual Studio project depends on the shader compiler's stamp, and none on a file outside
# the repository and the build folder.
# MSBuild leaves files under the user's application data (the fetched compiler is one) out of what it remembers of a
# build: a command that depends on one looks changed for ever, and every build compiled every shader. Run as a script:
# cmake -DPROJECT=<the .vcxproj with the shaders> -DREPOSITORY=<folder> -DBUILD=<folder> -P ShaderDependencies.cmake

cmake_minimum_required(VERSION 3.25)

foreach(required PROJECT REPOSITORY BUILD)
	if("${${required}}" STREQUAL "")
		message(FATAL_ERROR "ShaderDependencies.cmake needs -D${required}=...")
	endif()
endforeach()

# One element per command and configuration, its files separated by '|': a list of CMake's cannot hold lists.
file(READ "${PROJECT}" text)
string(REPLACE ";" "|" text "${text}")
string(REGEX MATCHALL "<AdditionalInputs[^>]*>[^<]*\\.slang[^<]*" commands "${text}")
list(LENGTH commands count)
if(count EQUAL 0)
	message(FATAL_ERROR "${PROJECT} has no command that depends on a shader's source")
endif()

string(TOUPPER "${REPOSITORY}/" repository)
string(TOUPPER "${BUILD}/" build)
set(outside "")
set(withoutCompiler 0)
foreach(command IN LISTS commands)
	string(REGEX REPLACE "^<AdditionalInputs[^>]*>" "" files "${command}")
	string(REPLACE "\\" "/" files "${files}")
	string(REPLACE "|" ";" files "${files}")
	# The stamp of the compiler (CMake/StrataShaders.cmake): without it a new Slang would compile nothing again.
	if(NOT files MATCHES "/ShaderCompiler\\.txt")
		math(EXPR withoutCompiler "${withoutCompiler} + 1")
	endif()
	foreach(file IN LISTS files)
		# %(AdditionalInputs) is what a property sheet would add: nothing.
		if(file STREQUAL "" OR file STREQUAL "%(AdditionalInputs)")
			continue()
		endif()
		string(TOUPPER "${file}" upper)
		string(FIND "${upper}" "${repository}" inRepository)
		string(FIND "${upper}" "${build}" inBuild)
		if(NOT inRepository EQUAL 0 AND NOT inBuild EQUAL 0)
			list(APPEND outside "${file}")
		endif()
	endforeach()
endforeach()
list(REMOVE_DUPLICATES outside)
if(outside)
	list(JOIN outside "\n  " outside)
	message(FATAL_ERROR "Shader commands depend on files outside the repository and the build folder, so every build may compile every shader:\n  ${outside}")
endif()
if(withoutCompiler GREATER 0)
	message(FATAL_ERROR "${withoutCompiler} of ${count} shader commands do not depend on the shader compiler's stamp (ShaderCompiler.txt): another compiler would leave their output as it is")
endif()
message(STATUS "${count} shader commands depend on their compiler, and only on files of the repository and the build folder")
