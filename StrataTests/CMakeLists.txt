# Strata automated tests (doctest).
#
# Test suites whose names start with "GPU" need a Vulkan-capable device; they are registered as a
# separate CTest test labelled "gpu" so machines without a GPU can run `ctest -LE gpu`. Suites named "Perf.*" and
# "PerfGPU.*" are the perf tests (label "perf", Release and Dist only).

# Small shared library used by the DynamicLibrary tests.
add_library(StrataTestLibrary SHARED "${CMAKE_CURRENT_SOURCE_DIR}/TestLibrary/TestLibrary.cpp")
strata_configure_target(StrataTestLibrary)
set_target_properties(StrataTestLibrary PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

# Script modules used by the scripting tests, built with the same compiler and configuration as the engine:
#   API         exercises the entire script API
#   ReloadV1/V2 two versions of one module for the hot reload tests
#   Faults      scripts that crash on purpose; LoadFault crashes while loading
#   ABIMismatch and Malformed are written against the C ABI directly and are refused by the engine
#   NewerSDK    describes itself with a larger StrataScriptModuleAPI, as a module of a newer SDK would
#   Dependent   links StrataTestScriptDependency, a library built into a directory of its own
#   FeatureTest the scripts of the feature test project (FeatureTest/Scripts), which exercise every SDK and host API
#               function in the feature scene (see Docs/DeveloperGuide.md, "Feature test")
set(STRATA_TEST_SCRIPTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Scripts")
add_library(StrataTestScriptDependency SHARED "${STRATA_TEST_SCRIPTS_DIR}/Dependency/ScriptDependency.cpp")
strata_configure_target(StrataTestScriptDependency)
set_target_properties(StrataTestScriptDependency PROPERTIES
	CXX_VISIBILITY_PRESET hidden
	VISIBILITY_INLINES_HIDDEN ON
	RUNTIME_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>/ScriptDependency"
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/$<CONFIG>/ScriptDependency"
	FOLDER "Strata/TestScripts")
strata_add_script_module(StrataTestScriptsDependent SOURCES "${STRATA_TEST_SCRIPTS_DIR}/Dependent/DependentScripts.cpp")
target_link_libraries(StrataTestScriptsDependent PRIVATE StrataTestScriptDependency)
strata_add_script_module(StrataTestScriptsAPI SOURCE_DIR "${STRATA_TEST_SCRIPTS_DIR}/API")
strata_add_script_module(StrataTestScriptsReloadV1 SOURCES "${STRATA_TEST_SCRIPTS_DIR}/Reload/ReloadScripts.cpp")
target_compile_definitions(StrataTestScriptsReloadV1 PRIVATE ST_TEST_RELOAD_VERSION=1)
strata_add_script_module(StrataTestScriptsReloadV2 SOURCES "${STRATA_TEST_SCRIPTS_DIR}/Reload/ReloadScripts.cpp")
target_compile_definitions(StrataTestScriptsReloadV2 PRIVATE ST_TEST_RELOAD_VERSION=2)
strata_add_script_module(StrataTestScriptsFaults SOURCE_DIR "${STRATA_TEST_SCRIPTS_DIR}/Faults")
strata_add_script_module(StrataTestScriptsLoadFault SOURCE_DIR "${STRATA_TEST_SCRIPTS_DIR}/LoadFault")
strata_add_script_module(StrataTestScriptsABIMismatch NO_SDK_ENTRY SOURCES "${STRATA_TEST_SCRIPTS_DIR}/Invalid/ABIMismatch.cpp")
strata_add_script_module(StrataTestScriptsMalformed NO_SDK_ENTRY SOURCES "${STRATA_TEST_SCRIPTS_DIR}/Invalid/Malformed.cpp")
strata_add_script_module(StrataTestScriptsNewerSDK NO_SDK_ENTRY SOURCES "${STRATA_TEST_SCRIPTS_DIR}/NewerSDK/NewerSDKModule.cpp")
set(STRATA_FEATURE_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/FeatureTest")
strata_add_script_module(StrataTestScriptsFeatureTest SOURCE_DIR "${STRATA_FEATURE_TEST_DIR}/Scripts")
strata_add_script_module(StrataTestScriptsWorld SOURCE_DIR "${STRATA_TEST_SCRIPTS_DIR}/World")
set(STRATA_TEST_SCRIPT_MODULES
	StrataTestScriptsAPI
	StrataTestScriptsReloadV1
	StrataTestScriptsReloadV2
	StrataTestScriptsFaults
	StrataTestScriptsLoadFault
	StrataTestScriptsABIMismatch
	StrataTestScriptsMalformed
	StrataTestScriptsNewerSDK
	StrataTestScriptsDependent
	StrataTestScriptsFeatureTest
	StrataTestScriptsWorld)
foreach(module IN LISTS STRATA_TEST_SCRIPT_MODULES)
	strata_configure_target(${module})
	set_target_properties(${module} PROPERTIES FOLDER "Strata/TestScripts")
endforeach()

file(GLOB_RECURSE STRATA_TEST_SOURCES CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
	"${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
# Editor tests need the editor's libraries, which are only built with the editor.
if(NOT TARGET StrataEditorUI)
	file(GLOB_RECURSE STRATA_EDITOR_TEST_SOURCES CONFIGURE_DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/src/Editor/*.h"
		"${CMAKE_CURRENT_SOURCE_DIR}/src/Editor/*.cpp")
	list(REMOVE_ITEM STRATA_TEST_SOURCES ${STRATA_EDITOR_TEST_SOURCES})
endif()

# Tests of the optional modules (STRATA_WITH_*): a build without one leaves out its test folder, the other files that test
# little else (below), and the feature test (src/FeatureTest: the feature scene holds every component). Test cases elsewhere
# that need a module are guarded with #if ST_WITH_<MODULE>.
set(STRATA_TESTS_OF_PHYSICS "src/Physics/" "src/Perf/PhysicsPerfTests.cpp" "src/Perf/WorldPerfTests.cpp" "src/Scripting/ScriptPhysicsTests.cpp"
	"src/Scripting/ScriptCollisionTests.cpp" "src/Scripting/ScriptJointTests.cpp" "src/Navigation/NavigationAgentTests.cpp"
	"src/Navigation/NavigationDoorTests.cpp")
set(STRATA_TESTS_OF_AUDIO "src/Audio/" "src/Core/ApplicationAudioTests.cpp" "src/Scripting/ScriptAudioTests.cpp")
set(STRATA_TESTS_OF_ANIMATION "src/Animation/" "src/Asset/GltfSkinImportTests.cpp" "src/Asset/ModelClipImportTests.cpp"
	"src/Asset/RestPoseCheckTests.cpp" "src/Asset/CharacterFileTests.cpp" "src/Perf/AnimationPerfTests.cpp" "src/Renderer/GPUAnimationTests.cpp" "src/Renderer/RenderSceneSkinTests.cpp"
	"src/Scripting/ScriptAnimationTests.cpp")
set(STRATA_TESTS_OF_VFX "src/VFX/" "src/Scripting/ScriptEffectsTests.cpp")
set(STRATA_TESTS_OF_NAVIGATION "src/Navigation/" "src/Perf/NavigationPerfTests.cpp" "src/Scripting/ScriptNavigationTests.cpp")
# The window backend's (STRATA_WITH_GLFW): tests of real windows. A backend, not a module: the feature test needs no window.
set(STRATA_TESTS_OF_GLFW "src/Core/GPUWindowTests.cpp" "src/Core/ApplicationIconTests.cpp" "src/Platform/DockIconTests.cpp")
set(STRATA_TESTS_HAVE_EVERY_MODULE ON)
foreach(module IN ITEMS PHYSICS AUDIO ANIMATION VFX NAVIGATION)
	if(NOT STRATA_WITH_${module})
		set(STRATA_TESTS_HAVE_EVERY_MODULE OFF)
		list(APPEND STRATA_TESTS_LEFT_OUT ${STRATA_TESTS_OF_${module}})
	endif()
endforeach()
if(NOT STRATA_WITH_GLFW)
	list(APPEND STRATA_TESTS_LEFT_OUT ${STRATA_TESTS_OF_GLFW})
endif()
if(NOT STRATA_TESTS_HAVE_EVERY_MODULE)
	list(APPEND STRATA_TESTS_LEFT_OUT "src/FeatureTest/")
endif()
foreach(leftOut IN LISTS STRATA_TESTS_LEFT_OUT)
	if(leftOut MATCHES "/$")
		list(FILTER STRATA_TEST_SOURCES EXCLUDE REGEX "^${CMAKE_CURRENT_SOURCE_DIR}/${leftOut}")
	else()
		list(REMOVE_ITEM STRATA_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/${leftOut}")
	endif()
endforeach()

# The perf tests (src/Perf, see Docs/DeveloperGuide.md, "Perf tests") write their results here, one file per
# configuration.
set(STRATA_PERF_RESULTS_DIR "${CMAKE_BINARY_DIR}/PerfResults")

add_executable(StrataTests ${STRATA_TEST_SOURCES})
strata_configure_target(StrataTests)
# GCC before 14.4 reports false -Warray-bounds and -Wstringop-overflow errors at -O3 in the tests' Dist build (asserts
# compiled out change what is inlined): a memcpy into a std::string temporary or a struct holding strings, "forming
# offset [32, 48] is out of the bounds [0, 32]" or "writing 33 bytes into a region of size 16", where libstdc++ copies
# into the string's heap buffer, not its 32-byte object or 16-byte inline buffer. GCC 14.2 (Ubuntu 24.04, the release
# workflow's compiler) reports both in five test files; GCC 14.4 compiles the same commands clean. The engine keeps the
# warnings on every compiler.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14.4)
	target_compile_options(StrataTests PRIVATE -Wno-array-bounds -Wno-stringop-overflow)
endif()
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/src" FILES ${STRATA_TEST_SOURCES})
# The engine with its tooling (the asset pipeline: importers; the network: the RPC tests; ImGui: the UI tests).
# StrataScriptCore: the scripting tests call the script C ABI directly.
target_link_libraries(StrataTests PRIVATE Strata StrataTooling StrataScriptCore doctest stb)
# Renderer.ShaderTool and Renderer.ShaderModules read SPIR-V with the shader tool's code (CMake/StrataShaderTool).
target_link_libraries(StrataTests PRIVATE StrataShaderToolCore)
# Docs.Manual tests what makes the Manual's pages (CMake/StrataManualTool).
target_link_libraries(StrataTests PRIVATE StrataManualToolCore)
# Renderer.DeviceFault builds the Vulkan structs VK_EXT_device_fault reports, and GPU.Renderer reads the device's extension
# list through the engine's Vulkan dispatcher.
target_link_libraries(StrataTests PRIVATE Vulkan::Headers)
# The references of the light tests, optimized in every configuration.
add_subdirectory(Reference)
target_link_libraries(StrataTests PRIVATE StrataTestsReference)
# The glTF tests compress models with meshoptimizer's encoders (EXT_meshopt_compression), which the engine only decodes.
target_link_libraries(StrataTests PRIVATE meshoptimizer)
# The physics tests drive box3d directly too, among them box3d's own cross-platform determinism scenario (its golden hash,
# Physics.Box3D): compiled from the vendored sources as box3d compiles itself (C17, no floating-point contraction), for the
# tests only.
if(STRATA_WITH_PHYSICS)
	set(BOX3D_SHARED_DIR "${PROJECT_SOURCE_DIR}/Strata/vendor/box3d/shared")
	add_library(StrataTestsBox3DScenarios STATIC "${BOX3D_SHARED_DIR}/determinism.c" "${BOX3D_SHARED_DIR}/human.c" "${BOX3D_SHARED_DIR}/utils.c")
	set_target_properties(StrataTestsBox3DScenarios PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED YES C_EXTENSIONS YES FOLDER "Vendor")
	target_include_directories(StrataTestsBox3DScenarios SYSTEM PUBLIC "${BOX3D_SHARED_DIR}")
	target_link_libraries(StrataTestsBox3DScenarios PUBLIC box3d)
	# Vendor code: compiled without warnings, like the library it exercises.
	if(MSVC)
		target_compile_options(StrataTestsBox3DScenarios PRIVATE /W0)
	else()
		target_compile_options(StrataTestsBox3DScenarios PRIVATE -w)
	endif()
	if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
		if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
			target_compile_options(StrataTestsBox3DScenarios PRIVATE /clang:-ffp-contract=off)
		else()
			target_compile_options(StrataTestsBox3DScenarios PRIVATE -ffp-contract=off)
		endif()
	endif()
	target_link_libraries(StrataTests PRIVATE box3d StrataTestsBox3DScenarios)
endif()
# The editor's UI library brings the editor core; the UI tests draw it headless (src/Editor/ImGuiHarness.h).
if(TARGET StrataEditorUI)
	target_link_libraries(StrataTests PRIVATE StrataEditorUI)
	# One UI test checks the viewport's gizmo (ImGuizmo), which the editor's UI library links privately.
	target_link_libraries(StrataTests PRIVATE ImGuizmo)
	# The samples the editor offers are copied next to the executables; the tests check that copy.
	add_dependencies(StrataTests StrataSamples)
	# The effect presets' files too (vfx.create and vfx.addPreset read them where the editor finds them).
	add_dependencies(StrataTests StrataPresets)
	# And the scripts for Blender, which the editor looks for beside the program.
	add_dependencies(StrataTests StrataBlenderScripts)
	# And the Manual's pages, which Help > Manual opens and Docs.Manual checks.
	add_dependencies(StrataTests StrataManual)
endif()
target_include_directories(StrataTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
# Its own precompiled header rather than one reused from the editor's libraries: reuse needs identical definitions, and
# the tests define their own (below). TestMain.cpp defines DOCTEST_CONFIG_IMPLEMENT before including doctest.
strata_precompile_headers(StrataTests "${CMAKE_CURRENT_SOURCE_DIR}/src/TestsPch.h")
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/TestMain.cpp" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
# DOCTEST_CONFIG_NO_POSIX_SIGNALS: CrashGuard owns the fault signals (and the alternate signal stack) of the process.
# doctest would install its own handlers around every test case and then restore the ones from before, removing the
# guard's handlers and leaving crashes in scripts uncontained (or reported as test failures).
target_compile_definitions(StrataTests PRIVATE
	DOCTEST_CONFIG_NO_POSIX_SIGNALS
	"STRATA_TEST_LIBRARY_NAME=\"$<TARGET_FILE_NAME:StrataTestLibrary>\""
	"STRATA_TEST_SCRIPT_DEPENDENCY=\"$<TARGET_FILE:StrataTestScriptDependency>\""
	"STRATA_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\""
	"STRATA_FEATURE_TEST_DIR=\"${STRATA_FEATURE_TEST_DIR}\""
	"STRATA_LAYER_LIBRARIES_FILE=\"${PROJECT_BINARY_DIR}/Strata/LayerLibraries.json\""
	"STRATA_PERF_RESULTS_FILE=\"${STRATA_PERF_RESULTS_DIR}/$<CONFIG>.json\"")
# Test cases that need the engine's full set of systems or components (their order, their count, a scene with all of
# them) are guarded with #if ST_TESTS_HAVE_EVERY_MODULE, 1 or 0: a definition, like ST_WITH_*, so that a file that misses
# an include can never read it as 0 and compile its cases out of every build.
target_compile_definitions(StrataTests PRIVATE "ST_TESTS_HAVE_EVERY_MODULE=$<BOOL:${STRATA_TESTS_HAVE_EVERY_MODULE}>")
# Code outside src/Editor that calls the editor tests' helpers (TestMain's helper modes) is guarded with
# #if ST_TESTS_HAVE_EDITOR, 1 or 0 the same way: builds without the editor leave src/Editor out.
target_compile_definitions(StrataTests PRIVATE "ST_TESTS_HAVE_EDITOR=$<TARGET_EXISTS:StrataEditorUI>")
foreach(module IN LISTS STRATA_TEST_SCRIPT_MODULES)
	string(REPLACE "StrataTestScripts" "" moduleKind "${module}")
	string(TOUPPER "${moduleKind}" moduleKind)
	target_compile_definitions(StrataTests PRIVATE "STRATA_TEST_SCRIPTS_${moduleKind}=\"$<TARGET_FILE_NAME:${module}>\"")
endforeach()
add_dependencies(StrataTests StrataTestLibrary ${STRATA_TEST_SCRIPT_MODULES})

# The CLI tests (src/CLI) compile only when StrataCLI is part of the build.
if(TARGET StrataCLILib)
	target_link_libraries(StrataTests PRIVATE StrataCLILib)
	target_compile_definitions(StrataTests PRIVATE STRATA_TESTS_HAVE_CLI)
endif()
# Tests that run the StrataRuntime executable compile only when it is part of the build.
if(TARGET StrataRuntime)
	target_compile_definitions(StrataTests PRIVATE STRATA_TESTS_HAVE_RUNTIME)
endif()

if(WIN32)
	target_sources(StrataTests PRIVATE "${PROJECT_SOURCE_DIR}/CMake/Strata.manifest")
	# The tests read stamped executables' version information as Windows does (GetFileVersionInfoW: Tests::ReadExecutableVersion).
	target_link_libraries(StrataTests PRIVATE version)
endif()

# The feature test (FeatureTest/, see Docs/DeveloperGuide.md, "Feature test") runs as its own test; its GPU suite runs
# with the GPU tests.
set(STRATA_FEATURE_TEST_SUITES "FeatureTest,Editor.FeatureTest")

# The suites without a CTest of their own run in shards, StrataTests.Core.<Shard> (label core; ctest -R StrataTests.Core
# selects them all), so that ctest -j runs them side by side: CoreShards.json lists the shards, the suites that have their
# own CTests and those only a tool runs (NamedRuns), and Testing.Shards checks that every suite is in exactly one. Suites
# ending in .Sweep run a sample of their corruption sweep in their shard and all of it in StrataTests.Fuzz.
set(STRATA_CORE_SHARDS_FILE "${CMAKE_CURRENT_SOURCE_DIR}/CoreShards.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${STRATA_CORE_SHARDS_FILE}")
file(READ "${STRATA_CORE_SHARDS_FILE}" STRATA_CORE_SHARDS)
set(STRATA_OWN_TEST_SUITES "")
string(JSON STRATA_OWN_TEST_COUNT LENGTH "${STRATA_CORE_SHARDS}" OwnTests)
math(EXPR STRATA_LAST_OWN_TEST "${STRATA_OWN_TEST_COUNT} - 1")
foreach(index RANGE ${STRATA_LAST_OWN_TEST})
	string(JSON suiteCount LENGTH "${STRATA_CORE_SHARDS}" OwnTests ${index} Suites)
	math(EXPR lastSuite "${suiteCount} - 1")
	foreach(suiteIndex RANGE ${lastSuite})
		string(JSON suite GET "${STRATA_CORE_SHARDS}" OwnTests ${index} Suites ${suiteIndex})
		list(APPEND STRATA_OWN_TEST_SUITES "${suite}")
	endforeach()
endforeach()
string(JSON STRATA_SHARD_COUNT LENGTH "${STRATA_CORE_SHARDS}" Shards)
math(EXPR STRATA_LAST_SHARD "${STRATA_SHARD_COUNT} - 1")
foreach(index RANGE ${STRATA_LAST_SHARD})
	string(JSON shardName GET "${STRATA_CORE_SHARDS}" Shards ${index} Name)
	set(shardSuites "")
	string(JSON suiteCount LENGTH "${STRATA_CORE_SHARDS}" Shards ${index} Suites)
	math(EXPR lastSuite "${suiteCount} - 1")
	foreach(suiteIndex RANGE ${lastSuite})
		string(JSON suite GET "${STRATA_CORE_SHARDS}" Shards ${index} Suites ${suiteIndex})
		list(APPEND shardSuites "${suite}")
	endforeach()
	# The suites of the own CTests never run in a shard, whatever its filters say.
	set(shardExcludes ${STRATA_OWN_TEST_SUITES})
	string(JSON excludeType ERROR_VARIABLE excludeError TYPE "${STRATA_CORE_SHARDS}" Shards ${index} Exclude)
	if(NOT excludeError)
		string(JSON excludeCount LENGTH "${STRATA_CORE_SHARDS}" Shards ${index} Exclude)
		math(EXPR lastExclude "${excludeCount} - 1")
		foreach(excludeIndex RANGE ${lastExclude})
			string(JSON exclude GET "${STRATA_CORE_SHARDS}" Shards ${index} Exclude ${excludeIndex})
			list(APPEND shardExcludes "${exclude}")
		endforeach()
	endif()
	string(REPLACE ";" "," shardSuites "${shardSuites}")
	string(REPLACE ";" "," shardExcludes "${shardExcludes}")
	add_test(NAME StrataTests.Core.${shardName}
		COMMAND StrataTests "--test-suite=${shardSuites}" "--test-suite-exclude=${shardExcludes}" --no-intro=true
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
	set_tests_properties(StrataTests.Core.${shardName} PROPERTIES LABELS "core")
endforeach()

# Every corruption sweep in full (STRATA_TEST_SWEEP=full: Tests::SelectSweepOffsets), in the optimized configurations,
# which every Release ctest -LE perf (CI's included) runs: the Core shards' samples leave nothing unchecked.
string(JSON STRATA_FUZZ_SUITE_COUNT LENGTH "${STRATA_CORE_SHARDS}" FuzzSuites)
math(EXPR STRATA_LAST_FUZZ_SUITE "${STRATA_FUZZ_SUITE_COUNT} - 1")
set(STRATA_FUZZ_SUITES "")
foreach(index RANGE ${STRATA_LAST_FUZZ_SUITE})
	string(JSON suite GET "${STRATA_CORE_SHARDS}" FuzzSuites ${index})
	list(APPEND STRATA_FUZZ_SUITES "${suite}")
endforeach()
string(REPLACE ";" "," STRATA_FUZZ_SUITES "${STRATA_FUZZ_SUITES}")
add_test(NAME StrataTests.Fuzz
	COMMAND StrataTests "--test-suite=${STRATA_FUZZ_SUITES}" --no-intro=true
	CONFIGURATIONS Release Dist
	WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
set_tests_properties(StrataTests.Fuzz PROPERTIES LABELS "fuzz" ENVIRONMENT "STRATA_TEST_SWEEP=full")

# Perf tests: suites Perf.* (CPU) and PerfGPU.* (GPU) measure metrics against the budgets in Perf/Budgets.json, so they
# exist only in optimized configurations. They run serially (other tests running beside them would skew the numbers) and
# write PerfResults/<config>.json, which the clean step removes first so that a run's file holds that run's results.
add_test(NAME StrataTests.PerfResults.Clean
	COMMAND "${CMAKE_COMMAND}" -E rm -f "${STRATA_PERF_RESULTS_DIR}/$<CONFIG>.json"
	CONFIGURATIONS Release Dist)
set_tests_properties(StrataTests.PerfResults.Clean PROPERTIES LABELS "perf" FIXTURES_SETUP StrataPerfResults)

add_test(NAME StrataTests.Perf
	COMMAND StrataTests --test-suite=Perf.* --no-intro=true
	CONFIGURATIONS Release Dist
	WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
set_tests_properties(StrataTests.Perf PROPERTIES LABELS "perf" RUN_SERIAL TRUE FIXTURES_REQUIRED StrataPerfResults)

# The GPU suites measure on a device without validation layers, which would multiply the CPU cost of every GPU call.
# PerfGPU.Editor measures the frames of the real editor (src/Editor/EditorFramePerfTests.cpp).
set(STRATA_PERF_GPU_ENVIRONMENT "STRATA_TEST_GPU_VALIDATION=0")
if(TARGET StrataEditor)
	list(APPEND STRATA_PERF_GPU_ENVIRONMENT "STRATA_TEST_EDITOR_PATH=$<TARGET_FILE:StrataEditor>")
endif()
# PerfGPU.Streaming runs the exported stress game with --perf-log.
if(TARGET StrataRuntime)
	list(APPEND STRATA_PERF_GPU_ENVIRONMENT "STRATA_TEST_RUNTIME_PATH=$<TARGET_FILE:StrataRuntime>")
endif()
# PerfGPU.Samples runs in a CTest of its own (StrataTests.PerfGPU.Samples), after the sample test that exports its game.
add_test(NAME StrataTests.PerfGPU
	COMMAND StrataTests --test-suite=PerfGPU.* --test-suite-exclude=PerfGPU.Samples* --no-intro=true
	CONFIGURATIONS Release Dist
	WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
set_tests_properties(StrataTests.PerfGPU PROPERTIES
	LABELS "perf;gpu"
	RUN_SERIAL TRUE
	FIXTURES_REQUIRED StrataPerfResults
	ENVIRONMENT "${STRATA_PERF_GPU_ENVIRONMENT}")

# Suites whose names start with "Package" build script modules with the real toolchain (CMake and the compiler). Every
# test of the package label holds the "toolchain" lock: concurrent builds through one toolchain are a known source of
# flaky failures (MSBuild's and mspdbsrv's C1090 and LNK errors), so ctest -j runs them one at a time.
add_test(NAME StrataTests.Package
	COMMAND StrataTests "--test-suite=Package*" --no-intro=true
	WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
set_tests_properties(StrataTests.Package PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain)

if(STRATA_TESTS_HAVE_EVERY_MODULE)
	add_test(NAME StrataTests.FeatureTest
		COMMAND StrataTests "--test-suite=${STRATA_FEATURE_TEST_SUITES}" --no-intro=true
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
	set_tests_properties(StrataTests.FeatureTest PROPERTIES LABELS "feature")
endif()

add_test(NAME StrataTests.GPU
	COMMAND StrataTests --test-suite=GPU* --test-suite-exclude=GPU.SceneRenderer.GlobalIllumination* --no-intro=true
	WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
set_tests_properties(StrataTests.GPU PROPERTIES LABELS "gpu")
# The GI suites render thousands of frames and take as long in Debug as every other GPU suite together: they run beside
# StrataTests.GPU in the CTests CoreShards.json splits them into (OwnTests with a RaysTest), so that ctest -j keeps the GPU label within
# one GPU-lock hold and none of them comes near its time. Each runs twice: as it is, and as its RaysTest, the same cases with the
# probes' rays traced against the scene's triangles (on a device that does; elsewhere it says "skipped: no ray tracing"),
# without those it would only repeat (RaysExclude: the voxels' own, the count of this process's GPU time, and the rays' own,
# whose cases name their tracer).
foreach(index RANGE ${STRATA_LAST_OWN_TEST})
	string(JSON raysTest ERROR_VARIABLE raysError GET "${STRATA_CORE_SHARDS}" OwnTests ${index} RaysTest)
	if(raysError)
		continue()
	endif()
	string(JSON ownTest GET "${STRATA_CORE_SHARDS}" OwnTests ${index} Test)
	foreach(member IN ITEMS Suites Exclude RaysExclude)
		set(filters${member} "")
		string(JSON filterCount ERROR_VARIABLE filterError LENGTH "${STRATA_CORE_SHARDS}" OwnTests ${index} ${member})
		if(NOT filterError)
			math(EXPR lastFilter "${filterCount} - 1")
			foreach(filterIndex RANGE ${lastFilter})
				string(JSON filter GET "${STRATA_CORE_SHARDS}" OwnTests ${index} ${member} ${filterIndex})
				list(APPEND filters${member} "${filter}")
			endforeach()
		endif()
	endforeach()
	set(filtersRaysExclude ${filtersExclude} ${filtersRaysExclude})
	string(REPLACE ";" "," filtersSuites "${filtersSuites}")
	string(REPLACE ";" "," filtersExclude "${filtersExclude}")
	string(REPLACE ";" "," filtersRaysExclude "${filtersRaysExclude}")
	add_test(NAME ${ownTest}
		COMMAND StrataTests "--test-suite=${filtersSuites}" "--test-suite-exclude=${filtersExclude}" --no-intro=true
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
	add_test(NAME ${raysTest}
		COMMAND StrataTests "--test-suite=${filtersSuites}" "--test-suite-exclude=${filtersRaysExclude}" --gi-rays --no-intro=true
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
	set_tests_properties(${ownTest} ${raysTest} PROPERTIES LABELS "gpu" TIMEOUT 3000)
endforeach()
# The device as on a graphics card without ray tracing, which no machine these tests run on may be: what the renderer, the
# structures and the statistics do there.
add_test(NAME StrataTests.GPU.NoRayTracing
	COMMAND StrataTests --test-suite=GPU.Renderer,GPU.Renderer.AccelerationStructures,GPU.SceneRenderer.PathTracing,GPU.SceneRenderer.GlobalIlluminationRays,GPU.SceneRenderer.TracedReflections,GPU.Runtime.GameRenderer,GPU.Editor.Viewport --no-ray-tracing --no-intro=true
	WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
set_tests_properties(StrataTests.GPU.NoRayTracing PROPERTIES LABELS "gpu")
# The device as on a graphics card without clip distances, which every driver these tests run on has: planes are not drawn and
# say why, and nothing makes a shader that needs them.
add_test(NAME StrataTests.GPU.NoClipDistances
	COMMAND StrataTests --test-suite=GPU.Renderer,GPU.SceneRenderer.ClipPlane,GPU.SceneRenderer.PlanarReflections* --no-clip-distances --no-intro=true
	WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
set_tests_properties(StrataTests.GPU.NoClipDistances PROPERTIES LABELS "gpu")

# The Dock icon (Platform.DockIcon) needs the window server but no GPU: a test of its own on the Mac, labelled gpu like the
# other tests that need a display.
if(APPLE AND STRATA_WITH_GLFW)
	add_test(NAME StrataTests.DockIcon
		COMMAND StrataTests --test-suite=Platform.DockIcon --no-intro=true
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
	set_tests_properties(StrataTests.DockIcon PROPERTIES LABELS "gpu")
endif()

# The version in the release archives' names: empty follows the project's version, other values must be it with an
# optional pre-release suffix (CMake/StrataPackageVersion.cmake).
add_test(NAME StrataPackaging.Version COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/Packaging/PackageVersionTests.cmake")

# The Slang pin's fetch (CMake/StrataSlang.cmake): a fake archive through file:// URLs into a private cache, the digest
# check, cache hits without the archive, the error texts, the per-user folders and the host key in script mode.
add_test(NAME StrataSlang.Fetch
	COMMAND "${CMAKE_COMMAND}" "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/SlangFetchTest/$<CONFIG>"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/SlangFetchTests.cmake")

# The console route stays open: every embedded shader also compiles to HLSL (slangc -target hlsl over the build's shader
# manifest, no DXC; Shaders/TargetHLSL.cmake). No label, so every CI job that runs ctest -LE "gpu|perf" runs it (the Dist
# job runs only the package tests).
get_property(strataSlangc GLOBAL PROPERTY STRATA_SLANGC)
get_property(strataShaderEntries GLOBAL PROPERTY STRATA_SHADER_ENTRIES)
add_test(NAME StrataShaders.TargetHLSL
	COMMAND "${CMAKE_COMMAND}" "-DSLANGC=${strataSlangc}" "-DENTRIES=${strataShaderEntries}" "-DREPOSITORY=${PROJECT_SOURCE_DIR}"
		"-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/ShaderTargets/hlsl/$<CONFIG>" -P "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/TargetHLSL.cmake")
set_tests_properties(StrataShaders.TargetHLSL PROPERTIES TIMEOUT 300)

# The tool that embeds the shaders takes folders of any name (Shaders/ShaderToolPaths.cmake).
add_test(NAME StrataShaders.ToolPaths
	COMMAND "${CMAKE_COMMAND}" "-DTOOL=$<TARGET_FILE:StrataShaderTool>" "-DMODULE=${PROJECT_BINARY_DIR}/Strata/EmbeddedShaders/ImGui.vert.raw.spv"
		"-DWORK=${CMAKE_CURRENT_BINARY_DIR}/ShaderToolPaths/$<CONFIG>" -P "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/ShaderToolPaths.cmake")

# A build with nothing changed compiles no shader (Shaders/ShaderDependencies.cmake). Only MSBuild forgets some files.
if(CMAKE_GENERATOR MATCHES "Visual Studio")
	add_test(NAME StrataShaders.Dependencies
		COMMAND "${CMAKE_COMMAND}" "-DPROJECT=${PROJECT_BINARY_DIR}/Strata/Strata_Renderer.vcxproj" "-DREPOSITORY=${PROJECT_SOURCE_DIR}"
			"-DBUILD=${PROJECT_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/ShaderDependencies.cmake")
endif()

# The look-dev harness's checks that need no editor (PNG, signed differences, the per-mode summary): no editor guard, so
# every build that runs CTest has it, also the one without the editor; StrataTools.LookDev, below, captures with the
# editor and needs a GPU. The StrataTools.* tests need Python 3; without it at configure time the tests still exist and
# fail saying so.
find_package(Python3 3.10 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.LookDevOffline
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/LookDev.py" selftest
			--output "${CMAKE_CURRENT_BINARY_DIR}/LookDevOffline/$<CONFIG>")
else()
	add_test(NAME StrataTools.LookDevOffline
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.LookDevOffline" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.LookDevOffline PROPERTIES LABELS "tools" TIMEOUT 120)

# The rect lights' tables (Renderer/LTCTable.inl) are the output of Tools/ConvertLTCTable.py: the committed file is what
# the script writes for the values it pins, the layout holds, malformed sources are refused. No upstream file is needed.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.LTCTable
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/ConvertLTCTable.py" selftest)
else()
	add_test(NAME StrataTools.LTCTable
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.LTCTable" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.LTCTable PROPERTIES LABELS "tools" TIMEOUT 120)

# The perf lock (Tools/PerfLock.py) gives the commands it runs its standard streams and ends with their exit codes, also
# a windowed program's on Windows (the editor and the runtime are ones), runs builds below the normal CPU priority and
# what is timed at it, serves its waiters and the build semaphore's in a fair queue (arrival, priority, promotion, dead
# tickets, a fifth build), and never lets a command outlive its lock: under private locks that wait for no measurement,
# with short times.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.PerfLock
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/PerfLock.py" --selftest)
else()
	add_test(NAME StrataTools.PerfLock
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.PerfLock" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.PerfLock PROPERTIES LABELS "tools" TIMEOUT 300)

# The perf budgets' tool (Tools/PerfStability.py) proposes budgets by the guide's rules: they only go down, for counts too.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.PerfStability
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/PerfStability.py" --selftest)
else()
	add_test(NAME StrataTools.PerfStability
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.PerfStability" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.PerfStability PROPERTIES LABELS "tools" TIMEOUT 120)

# The soak tool (Tools/Soak.py) samples a running program's memory, handles and perf log and reports what grows and whether
# the device was lost: checked against stand-in programs that stay flat, leak and lose the device, and one that runs past
# its timeout.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.Soak
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/Soak.py" --selftest)
else()
	add_test(NAME StrataTools.Soak
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.Soak" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.Soak PROPERTIES LABELS "tools" TIMEOUT 120)

# The tool of CI's second GPU driver job (Tools/SecondGPU.py) reads its list, goes on after a case that crashes or hangs,
# runs a case again alone that takes the machine's memory, says what it had found when it is ended from outside, and fails on
# new failures, on known ones that pass and on names nothing has any more: against a stand-in for StrataTests.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.SecondGPU
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/SecondGPU.py" --selftest)
else()
	add_test(NAME StrataTools.SecondGPU
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.SecondGPU" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.SecondGPU PROPERTIES LABELS "tools" TIMEOUT 240)

# The two ends that stand-in leaves out, with StrataTests itself and no device: the tool reads what StrataTests prints of cases
# with known results (src/Testing/SecondGPUTraceCases.cpp), and the job's list names only suites and cases there are, so that
# whoever renames one renames it there. A build without some module or the editor lacks cases the list names.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.SecondGPUTrace
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/SecondGPU.py" trace --tests "$<TARGET_FILE:StrataTests>")
	set_tests_properties(StrataTools.SecondGPUTrace PROPERTIES LABELS "tools" TIMEOUT 120)
	if(STRATA_TESTS_HAVE_EVERY_MODULE AND STRATA_WITH_GLFW AND TARGET StrataEditorUI)
		add_test(NAME StrataTools.SecondGPUList
			COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/SecondGPU.py" names --tests "$<TARGET_FILE:StrataTests>")
		set_tests_properties(StrataTools.SecondGPUList PROPERTIES LABELS "tools" TIMEOUT 120)
	endif()
endif()

# The reader of CI's results (Tools/CIStatus.py) keeps that informational job apart from the jobs that decide.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.CIStatus
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/CIStatus.py" selftest)
else()
	add_test(NAME StrataTools.CIStatus
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.CIStatus" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.CIStatus PROPERTIES LABELS "tools" TIMEOUT 120)

# The reference pictures' tool (Tools/ReferencePictures.py) runs the suite ReferencePictures, which no CTest does, with what its
# options ask for, and says which sheets were made: checked against a stand-in for StrataTests.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.ReferencePictures
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/ReferencePictures.py" --selftest)
else()
	add_test(NAME StrataTools.ReferencePictures
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.ReferencePictures" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.ReferencePictures PROPERTIES LABELS "tools" TIMEOUT 120)

# The scripts for Blender (Blender/): what they decide without Blender (reading models, rates, legs, names, differences, the
# corrections of "Spread This Change"), and that every one of them compiles. Tools/CheckBlender.py run checks them in real
# Blenders, by hand: no test depends on one.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.BlenderScripts
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/CheckBlender.py" selftest)
else()
	add_test(NAME StrataTools.BlenderScripts
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.BlenderScripts" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.BlenderScripts PROPERTIES LABELS "tools" TIMEOUT 120)

# The Showcase's effects' textures (Tools/GenerateVFXTextures.py needs only Python and the source tree, so every build that
# runs CTest checks them): the committed ones equal what it writes (by their pixels) and their import settings (.meta)
# name its grid, wrap and usage; every frame keeps its margin empty, the flame grows and wanes, the smoke swells and its
# normals bulge the right way, the embers' glow is cracks in a dark crust and tiles. StrataTools.VFXPresetTextures checks the
# effect presets' flipbooks (Presets/VFX/Flipbooks) the same way.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.VFXTextures
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/GenerateVFXTextures.py" selftest
			--committed "${PROJECT_SOURCE_DIR}/Samples/Showcase/Assets/Generated/VFX")
	add_test(NAME StrataTools.VFXPresetTextures
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/GenerateVFXTextures.py" selftest --set presets
			--committed "${PROJECT_SOURCE_DIR}/Presets/VFX/Flipbooks")
else()
	foreach(test IN ITEMS StrataTools.VFXTextures StrataTools.VFXPresetTextures)
		add_test(NAME ${test}
			COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=${test}" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
	endforeach()
endif()
set_tests_properties(StrataTools.VFXTextures StrataTools.VFXPresetTextures PROPERTIES LABELS "tools" TIMEOUT 300)

# The First Person kit's music (Tools/GenerateMusic.py): the committed loop is what the script writes, without a click where
# it starts again, a silent stretch or an empty side.
if(Python3_Interpreter_FOUND)
	add_test(NAME StrataTools.Music
		COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/GenerateMusic.py" check
			--committed "${PROJECT_SOURCE_DIR}/Samples/FirstPerson/Assets/Sounds/Music/Room.wav")
else()
	add_test(NAME StrataTools.Music
		COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.Music" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
endif()
set_tests_properties(StrataTools.Music PROPERTIES LABELS "tools" TIMEOUT 300)

# Games contain no tooling: the runtime's linker map names no object or library of Dear ImGui, ImGuizmo, the asset
# pipeline, the network or zstd's compressor (Architecture/CheckNoTooling.cmake; the configure checks what it links).
if(TARGET StrataRuntime)
	set(STRATA_RUNTIME_MAP_CHECKS "")
	# A build without a window backend: no GLFW in the game, and Platform/NoWindow's Window::Create in its place.
	if(NOT STRATA_WITH_GLFW)
		list(APPEND STRATA_RUNTIME_MAP_CHECKS "-DEXTRA_OBJECTS=GLFWWindow|GLFWApplicationIcon" "-DEXTRA_LIBRARIES=glfw3|glfw" "-DEXTRA_REQUIRED=NoWindow")
	endif()
	add_test(NAME StrataRuntime.NoTooling
		COMMAND "${CMAKE_COMMAND}" "-DMAP=$<TARGET_FILE_DIR:StrataRuntime>/StrataRuntime.map" ${STRATA_RUNTIME_MAP_CHECKS}
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Architecture/CheckNoTooling.cmake")
endif()

# Builds a game project's scripts through the StrataScriptCore package (outside this build, as game projects do) and
# checks that the engine loads the result. The package must give scripts the same glm definitions as the engine's glm
# target ('|'-separated, checked by the package project).
add_test(NAME StrataScriptCore.Package
	COMMAND "${CMAKE_COMMAND}"
		"-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/PackageProject"
		"-DBINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/PackageProject/$<CONFIG>"
		"-DENGINE_DIR=${PROJECT_SOURCE_DIR}"
		"-DEXPECTED_GLM_DEFINITIONS=$<JOIN:$<TARGET_PROPERTY:glm,INTERFACE_COMPILE_DEFINITIONS>,|>"
		"-DGENERATOR=${CMAKE_GENERATOR}"
		"-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
		"-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
		"-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
		"-DCONFIG=$<CONFIG>"
		"-DTEST_EXECUTABLE=$<TARGET_FILE:StrataTests>"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/PackageProject/BuildPackageProject.cmake")
set_tests_properties(StrataScriptCore.Package PROPERTIES LABELS "package" RESOURCE_LOCK toolchain)

# The same in the Dist configuration, whatever this build's configuration: CMake does not define Dist, so the package
# must for the scripts of a Dist engine to build.
add_test(NAME StrataScriptCore.PackageDist
	COMMAND "${CMAKE_COMMAND}"
		"-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/PackageProject"
		"-DBINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/PackageProject/DistCheck-$<CONFIG>"
		"-DENGINE_DIR=${PROJECT_SOURCE_DIR}"
		"-DEXPECTED_GLM_DEFINITIONS=$<JOIN:$<TARGET_PROPERTY:glm,INTERFACE_COMPILE_DEFINITIONS>,|>"
		"-DGENERATOR=${CMAKE_GENERATOR}"
		"-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
		"-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
		"-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
		"-DCONFIG=Dist"
		"-DTEST_EXECUTABLE=$<TARGET_FILE:StrataTests>"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/PackageProject/BuildPackageProject.cmake")
set_tests_properties(StrataScriptCore.PackageDist PROPERTIES LABELS "package" RESOURCE_LOCK toolchain)

# The real editor in a window, driven by a command script: catches startup, UI and shutdown failures.
if(TARGET StrataEditor)
	# The script creates a project in the build tree first, so the editor (not the launcher) draws its panels and viewport,
	# and saves viewport captures into the build tree (absolute paths, outside the project). It ends once the script is
	# done; the frame limit only stops a script that hangs, so the run does not depend on how fast frames are.
	set(STRATA_SMOKE_PROJECT_DIR "${CMAKE_CURRENT_BINARY_DIR}/SmokeProject")
	set(STRATA_SMOKE_CAPTURE_DIR "${CMAKE_CURRENT_BINARY_DIR}/SmokeCaptures")
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Editor/SmokeCommands.json.in" "${CMAKE_CURRENT_BINARY_DIR}/SmokeCommands.json" @ONLY)
	add_test(NAME StrataEditor.SmokeClean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_SMOKE_PROJECT_DIR}")
	set_tests_properties(StrataEditor.SmokeClean PROPERTIES FIXTURES_SETUP StrataEditorSmokeClean)
	add_test(NAME StrataEditor.Smoke
		COMMAND StrataEditor --no-automation --quit-after-commands --frames 3600 --windowed --commands "${CMAKE_CURRENT_BINARY_DIR}/SmokeCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.Smoke PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataEditorSmokeClean FIXTURES_SETUP StrataEditorSmokeCaptures)
	# The smoke script's capture shows the scene (grid, floor, crate), not a black or empty image.
	add_test(NAME StrataEditor.SmokeCaptureCheck COMMAND StrataTests --strata-test-helper=check-image "${STRATA_SMOKE_CAPTURE_DIR}/SmokeViewport.png")
	set_tests_properties(StrataEditor.SmokeCaptureCheck PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataEditorSmokeCaptures)
	# --screenshot with --quit-after-commands saves the frame the script ended on, well before the frame bound.
	add_test(NAME StrataEditor.QuitScreenshotClean COMMAND "${CMAKE_COMMAND}" -E rm -f "${CMAKE_CURRENT_BINARY_DIR}/QuitScreenshot.png")
	set_tests_properties(StrataEditor.QuitScreenshotClean PROPERTIES FIXTURES_SETUP StrataEditorQuitScreenshotClean)
	add_test(NAME StrataEditor.QuitScreenshot
		COMMAND StrataEditor --no-automation --quit-after-commands --frames 3600 --windowed --screenshot "${CMAKE_CURRENT_BINARY_DIR}/QuitScreenshot.png"
			--commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/WaitCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.QuitScreenshot PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataEditorQuitScreenshotClean
		FIXTURES_SETUP StrataEditorQuitScreenshot)
	add_test(NAME StrataEditor.QuitScreenshotCheck COMMAND StrataTests --strata-test-helper=check-image "${CMAKE_CURRENT_BINARY_DIR}/QuitScreenshot.png")
	set_tests_properties(StrataEditor.QuitScreenshotCheck PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataEditorQuitScreenshot)
	# --window-size opens a window of exactly that many pixels: the frame the script ended on has them (an even size, which a
	# Retina display, 2 pixels to a point, makes too).
	add_test(NAME StrataEditor.WindowSizeClean COMMAND "${CMAKE_COMMAND}" -E rm -f "${CMAKE_CURRENT_BINARY_DIR}/WindowSize.png")
	set_tests_properties(StrataEditor.WindowSizeClean PROPERTIES FIXTURES_SETUP StrataEditorWindowSizeClean)
	add_test(NAME StrataEditor.WindowSize
		COMMAND StrataEditor --no-automation --quit-after-commands --frames 3600 --window-size 816x460 --screenshot "${CMAKE_CURRENT_BINARY_DIR}/WindowSize.png"
			--commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/WaitCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.WindowSize PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataEditorWindowSizeClean FIXTURES_SETUP StrataEditorWindowSize)
	add_test(NAME StrataEditor.WindowSizeCheck COMMAND StrataTests --strata-test-helper=check-image "${CMAKE_CURRENT_BINARY_DIR}/WindowSize.png" --size 816x460)
	set_tests_properties(StrataEditor.WindowSizeCheck PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataEditorWindowSize)
	# Without a project a windowed editor opens into the launcher (and closes cleanly from it).
	add_test(NAME StrataEditor.LauncherSmoke
		COMMAND StrataEditor --no-automation --frames 30 --windowed --commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/LauncherCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.LauncherSmoke PROPERTIES LABELS "gpu")
	# What the graphics driver compiled is kept with a private session's files, never in the user's.
	set(STRATA_PIPELINE_SESSION_DIR "${CMAKE_CURRENT_BINARY_DIR}/PipelineSession")
	add_test(NAME StrataEditor.KeepsPipelinesClean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_PIPELINE_SESSION_DIR}")
	set_tests_properties(StrataEditor.KeepsPipelinesClean PROPERTIES FIXTURES_SETUP StrataEditorKeepsPipelinesClean)
	add_test(NAME StrataEditor.KeepsPipelines
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--no-automation|--frames|30|--windowed|--commands|${CMAKE_CURRENT_SOURCE_DIR}/Editor/LauncherCommands.json"
			"-DEXPECT_PATHS=${STRATA_PIPELINE_SESSION_DIR}/Pipelines.cache"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.KeepsPipelines PROPERTIES LABELS "gpu" TIMEOUT 120 FIXTURES_REQUIRED StrataEditorKeepsPipelinesClean
		ENVIRONMENT "STRATA_SESSION_DIR=${STRATA_PIPELINE_SESSION_DIR}")

	# The editor executable carries the strata mark as its icon (StrataEditor.rc.in).
	if(WIN32)
		add_test(NAME StrataEditor.Icon COMMAND StrataTests --strata-test-helper=check-icon "$<TARGET_FILE:StrataEditor>"
			"${PROJECT_SOURCE_DIR}/StrataEditor/Resources/Brand/StrataMark.ico")
	endif()

	# A failing command must fail the process, so scripted runs notice.
	add_test(NAME StrataEditor.FailingScript
		COMMAND StrataEditor --no-gpu --no-automation --frames 2 --commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/FailingCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.FailingScript PROPERTIES WILL_FAIL TRUE)

	# Commands that take frames (editor.wait) hold the script; the script must finish within the --frames budget...
	add_test(NAME StrataEditor.WaitingScript
		COMMAND StrataEditor --no-gpu --no-automation --frames 10 --commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/WaitCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	# ...or the run fails.
	add_test(NAME StrataEditor.UnfinishedScript
		COMMAND StrataEditor --no-gpu --no-automation --frames 5 --commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/UnfinishedCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.UnfinishedScript PROPERTIES WILL_FAIL TRUE)

	# Viewport captures need a GPU: without one the command fails with a clear error and the run with exit code 1.
	add_test(NAME StrataEditor.CaptureWithoutGPU
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=$<TARGET_FILE:StrataEditor>;--no-gpu;--no-automation;--frames;2;--commands;${CMAKE_CURRENT_SOURCE_DIR}/Editor/NoGpuCaptureCommands.json"
			"-DEXPECTED_OUTPUT=viewport[.]capture failed: viewport[.]capture needs a GPU"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	# So does --screenshot: the last frame's capture is answered with an empty image while the editor still runs (after
	# the last frame, before its layers go), so the run says why and exits with 1, neither crashing nor losing the code.
	add_test(NAME StrataEditor.ScreenshotWithoutGPU
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=$<TARGET_FILE:StrataEditor>;--no-gpu;--no-automation;--frames;3;--screenshot;${CMAKE_CURRENT_BINARY_DIR}/ScreenshotWithoutGPU.png"
			"-DEXPECTED_OUTPUT=Screenshot failed: Image is empty"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	# --no-ray-tracing makes the device as on a graphics card without ray tracing, which the log says.
	add_test(NAME StrataEditor.NoRayTracing
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--headless|--no-automation|--frames|3|--no-ray-tracing" "-DEXPECT=Ray tracing is switched off: start without --no-ray-tracing"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.NoRayTracing PROPERTIES LABELS "gpu" TIMEOUT 60)
	# And --no-clip-distances one without clip distances (no planar reflections).
	add_test(NAME StrataEditor.NoClipDistances
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--headless|--no-automation|--frames|3|--no-clip-distances" "-DEXPECT=Clip distances are switched off (--no-clip-distances)"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.NoClipDistances PROPERTIES LABELS "gpu" TIMEOUT 60)
	# Without them the editor asks for both: a card that has no ray tracing says something else.
	add_test(NAME StrataEditor.RayTracingByDefault
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--headless|--no-automation|--frames|3" "-DEXPECT=Graphics device: "
			"-DREJECT=Ray tracing is switched off|Clip distances are switched off"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.RayTracingByDefault PROPERTIES LABELS "gpu" TIMEOUT 60)
	# Without --frames a headless editor runs until editor.quit (here at the end of its script); a quit that does not
	# close it runs into the timeout.
	add_test(NAME StrataEditor.QuitScript
		COMMAND StrataEditor --no-gpu --no-automation --commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/QuitCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.QuitScript PROPERTIES TIMEOUT 60)
	# A quit before the script's last command fails the run: the rest of the script never ran.
	add_test(NAME StrataEditor.QuitBeforeScriptEnds
		COMMAND StrataEditor --no-gpu --no-automation --commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/QuitEarlyCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.QuitBeforeScriptEnds PROPERTIES WILL_FAIL TRUE TIMEOUT 60)

	# A session exported from the activity journal (editor.activity.export) and run on a copy of the project makes the same
	# scene and assets (see Editor/ReplaySession.cmake).
	add_test(NAME StrataEditor.Replay
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DTESTS=$<TARGET_FILE:StrataTests>"
			"-DCOMMANDS=${CMAKE_CURRENT_SOURCE_DIR}/Editor/ReplaySessionCommands.json.in"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/ReplaySession/$<CONFIG>"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ReplaySession.cmake")
	set_tests_properties(StrataEditor.Replay PROPERTIES TIMEOUT 300)
endif()

# Editor automation end to end (no GPU): the "EndToEnd" suites start the real editor headless and drive it with StrataCLI
# and its MCP server, the way an AI agent does, and read what the editor and the runtime print (EndToEnd.StandardStreams).
if(TARGET StrataEditor AND TARGET StrataCLI)
	set(STRATA_END_TO_END_ENVIRONMENT "STRATA_TEST_EDITOR_PATH=$<TARGET_FILE:StrataEditor>;STRATA_TEST_CLI_PATH=$<TARGET_FILE:StrataCLI>")
	if(TARGET StrataRuntime)
		list(APPEND STRATA_END_TO_END_ENVIRONMENT "STRATA_TEST_RUNTIME_PATH=$<TARGET_FILE:StrataRuntime>")
	endif()
	add_test(NAME StrataEditor.Automation
		COMMAND StrataTests --test-suite=EndToEnd* --no-intro=true
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
	set_tests_properties(StrataEditor.Automation PROPERTIES ENVIRONMENT "${STRATA_END_TO_END_ENVIRONMENT}" TIMEOUT 600)

	# The look-dev harness (Tools/LookDev.py) keeps working: it builds the look-dev project with this build's editor,
	# captures one shot small twice and checks every output (Docs/DeveloperGuide.md, "Look-dev harness"). Python 3 was
	# looked for above, beside StrataTools.LookDevOffline.
	if(Python3_Interpreter_FOUND)
		add_test(NAME StrataTools.LookDev
			COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/LookDev.py" selftest --build "$<TARGET_FILE_DIR:StrataEditor>"
				--output "${CMAKE_CURRENT_BINARY_DIR}/LookDevSelfTest/$<CONFIG>")
	else()
		add_test(NAME StrataTools.LookDev
			COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.LookDev" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
	endif()
	set_tests_properties(StrataTools.LookDev PROPERTIES LABELS "gpu;tools" TIMEOUT 900)

	# The showcase sample's ground is what its generator writes: the design's checks pass, two runs write the same bytes,
	# the committed models equal them, shots 2-4 see the sun where the layout says and the scripts' times of day
	# (Samples/Showcase/Scripts/Stations.h) are the generator's (Tools/GenerateShowcaseTerrain.py). So are the stations'
	# steps that the render test's commands and the look-dev shots hold, the script that retakes the sample's pictures
	# takes each complete, at its station and from its look-dev shot's camera, and the sample's Picture.png shows what its
	# Screenshots/Shot2.png shows.
	if(Python3_Interpreter_FOUND)
		add_test(NAME StrataTools.ShowcaseTerrain
			COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/GenerateShowcaseTerrain.py" selftest
				--committed "${PROJECT_SOURCE_DIR}/Samples/Showcase/Assets/Generated/Terrain"
				--stations "${PROJECT_SOURCE_DIR}/Samples/Showcase/Scripts/Stations.h"
				--sample "${PROJECT_SOURCE_DIR}/Samples/Showcase"
				--render-commands "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ShowcaseRenderCommands.json"
				--work "${CMAKE_CURRENT_BINARY_DIR}/ShowcaseTerrain/$<CONFIG>")
	else()
		add_test(NAME StrataTools.ShowcaseTerrain
			COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.ShowcaseTerrain" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
	endif()
	set_tests_properties(StrataTools.ShowcaseTerrain PROPERTIES LABELS "tools" TIMEOUT 300)
	# And its props: two runs write the same models and maps, the committed ones equal them (the maps by their pixels), the
	# bus's letterboard is vertical, every node has its triangles and every collision hull is convex (GenerateShowcaseProps.py).
	if(Python3_Interpreter_FOUND)
		add_test(NAME StrataTools.ShowcaseProps
			COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/Tools/GenerateShowcaseProps.py" selftest
				--committed "${PROJECT_SOURCE_DIR}/Samples/Showcase/Assets/Generated/Props"
				--work "${CMAKE_CURRENT_BINARY_DIR}/ShowcaseProps/$<CONFIG>")
	else()
		add_test(NAME StrataTools.ShowcaseProps
			COMMAND "${CMAKE_COMMAND}" "-DTEST_NAME=StrataTools.ShowcaseProps" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/PythonMissing.cmake")
	endif()
	set_tests_properties(StrataTools.ShowcaseProps PROPERTIES LABELS "tools" TIMEOUT 300)
endif()

# The runtime's command line, before any game is looked for: --help prints the usage and exits 0, an argument it does not
# understand prints the problem with the usage and exits 3 (CommandLineOptions::c_UsageExitCode), like the editor.
if(TARGET StrataRuntime)
	add_test(NAME StrataRuntime.Arguments.Help
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataRuntime>" "-DARGUMENTS=--help" "-DEXPECT=Usage: StrataRuntime [options]|--save-directory <folder>"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	add_test(NAME StrataRuntime.Arguments.Unknown
		COMMAND "${CMAKE_COMMAND}" "-DCOMMAND=$<TARGET_FILE:StrataRuntime>;--bogus" "-DEXPECTED_OUTPUT=Unknown argument '--bogus'.*Usage: StrataRuntime"
			-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
endif()

# Editor export to a playable game, then the exported runtime: headless without a GPU (--no-gpu, --headless), then in a
# window with rendering (label gpu).
if(TARGET StrataEditor AND TARGET StrataRuntime)
	set(STRATA_EXPORT_TEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/ExportSmoke")
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Editor/ExportCommands.json.in" "${CMAKE_CURRENT_BINARY_DIR}/ExportCommands.json" @ONLY)

	add_test(NAME StrataExport.Clean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_EXPORT_TEST_DIR}")
	set_tests_properties(StrataExport.Clean PROPERTIES FIXTURES_SETUP StrataExportClean)

	# Exports run in the background over several frames: the editor quits once the script is done (the frame limit only
	# bounds a hang).
	add_test(NAME StrataEditor.Export
		COMMAND StrataEditor --no-gpu --no-automation --quit-after-commands --frames 3600 --commands "${CMAKE_CURRENT_BINARY_DIR}/ExportCommands.json"
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataEditor>")
	set_tests_properties(StrataEditor.Export PROPERTIES FIXTURES_REQUIRED StrataExportClean FIXTURES_SETUP StrataExportedGame)

	add_test(NAME StrataRuntime.Smoke COMMAND "${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" --headless --frames 30)
	# The third export carries the game's identity: its log names the title and version, and its icon lies next to it.
	add_test(NAME StrataRuntime.Identity
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/BuildIdentity/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--headless|--frames|30" "-DEXPECT=Smoke Adventure 2.0.1 (Strata "
			"-DEXPECT_PATHS=${STRATA_EXPORT_TEST_DIR}/BuildIdentity/SmokeGame.png|${STRATA_EXPORT_TEST_DIR}/BuildIdentity/SmokeGame.stgame"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.Identity PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	# The fourth was exported after project.rename: its program and files have the new name, its title is the one it was given.
	add_test(NAME StrataRuntime.Renamed
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/BuildRenamed/Renamed Smoke${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--headless|--frames|30" "-DEXPECT=Smoke Adventure 2.0.1 (Strata "
			"-DEXPECT_PATHS=${STRATA_EXPORT_TEST_DIR}/BuildRenamed/Renamed Smoke.stgame|${STRATA_EXPORT_TEST_DIR}/BuildRenamed/Renamed Smoke.stpak"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.Renamed PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	set_tests_properties(StrataRuntime.Smoke PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	# The exported game's executable (the runtime, stamped with the game's version: PEResources) carries the strata mark as
	# its icon when the game has none (StrataRuntime.rc.in), and the game's icon and version information when it has them,
	# as Windows reads them.
	if(WIN32)
		add_test(NAME StrataRuntime.Icon COMMAND StrataTests --strata-test-helper=check-icon "${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"${PROJECT_SOURCE_DIR}/StrataEditor/Resources/Brand/StrataMark.ico")
		add_test(NAME StrataRuntime.GameIcon COMMAND StrataTests --strata-test-helper=check-icon
			"${STRATA_EXPORT_TEST_DIR}/BuildIdentity/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" "${CMAKE_CURRENT_SOURCE_DIR}/FeatureTest/Assets/Textures/Checker.png")
		add_test(NAME StrataRuntime.VersionInfo COMMAND StrataTests --strata-test-helper=check-version
			"${STRATA_EXPORT_TEST_DIR}/BuildIdentity/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" "FILEVERSION=2.0.1.0" "PRODUCTVERSION=2.0.1.0"
			"FileDescription=Smoke Adventure" "ProductName=Smoke Adventure" "FileVersion=2.0.1" "ProductVersion=2.0.1" "CompanyName=Strata Tests"
			"LegalCopyright=(c) 2026 Strata Tests" "InternalName=SmokeGame" "OriginalFilename=SmokeGame.exe")
		set_tests_properties(StrataRuntime.Icon StrataRuntime.GameIcon StrataRuntime.VersionInfo PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	endif()
	# Headless games run at 60 frames per second, so 180 frames are three seconds of game time (and of the clock), not a burst.
	add_test(NAME StrataRuntime.HeadlessPacing
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" "-DARGUMENTS=--headless|--frames|180"
			-DMIN_SECONDS=2 -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.HeadlessPacing PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	# --asset-budget-mb sets the GPU texture budget of the game's assets (logged at startup); anything but a positive whole
	# number of megabytes is refused.
	add_test(NAME StrataRuntime.AssetBudget
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--headless|--frames|5|--asset-budget-mb|64" "-DEXPECT=Asset budgets: GPU textures 64 MB"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.AssetBudget PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	add_test(NAME StrataRuntime.InvalidAssetBudget
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--headless;--frames;5;--asset-budget-mb;0"
			"-DEXPECTED_OUTPUT=asset-budget-mb needs a whole number of megabytes"
			-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
	set_tests_properties(StrataRuntime.InvalidAssetBudget PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	# A frame count or a game time that is not a positive whole number is refused, so a mistyped check cannot run forever.
	foreach(frames abc 0 -5)
		add_test(NAME StrataRuntime.InvalidFrames.${frames}
			COMMAND "${CMAKE_COMMAND}"
				"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--headless;--frames;${frames}"
				"-DEXPECTED_OUTPUT=--frames needs a positive whole number of frames"
				-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
		set_tests_properties(StrataRuntime.InvalidFrames.${frames} PROPERTIES FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
		add_test(NAME StrataRuntime.InvalidSeconds.${frames}
			COMMAND "${CMAKE_COMMAND}"
				"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--headless;--seconds;${frames}"
				"-DEXPECTED_OUTPUT=--seconds needs a positive whole number of seconds"
				-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
		set_tests_properties(StrataRuntime.InvalidSeconds.${frames} PROPERTIES FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	endforeach()
	# The screenshot is the last frame of a run that ends by itself: without --frames or --seconds there is none.
	add_test(NAME StrataRuntime.InvalidScreenshot
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--windowed;--screenshot;${STRATA_EXPORT_TEST_DIR}/Never.png"
			"-DEXPECTED_OUTPUT=--screenshot needs --frames <count> or --seconds <count>"
			-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
	set_tests_properties(StrataRuntime.InvalidScreenshot PROPERTIES FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	# --seconds ends the run with the frame by which the game played that long in fixed steps (180 of them, or a step or a
	# few more when a late frame runs several), however many frames that takes; headless at 60 frames per second, that is
	# three seconds of the clock too.
	add_test(NAME StrataRuntime.Seconds
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" "-DARGUMENTS=--headless|--seconds|3"
			"-DEXPECT=The game played 3." -DMIN_SECONDS=2 -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.Seconds PROPERTIES FIXTURES_REQUIRED StrataExportedGame TIMEOUT 120)
	# --perf-log writes a CSV row per frame (FramePerfLog), also headless; the check reads it back (Runtime/PerfLogReader.h).
	add_test(NAME StrataRuntime.PerfLog
		COMMAND "${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" --headless --frames 30 --perf-log "${STRATA_EXPORT_TEST_DIR}/PerfLog.csv")
	set_tests_properties(StrataRuntime.PerfLog PROPERTIES FIXTURES_REQUIRED StrataExportedGame FIXTURES_SETUP StrataRuntimePerfLog)
	add_test(NAME StrataRuntime.PerfLogCheck
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_EXPORT_TEST_DIR}/PerfLog.csv" 30 --nonzero Assets.Update --column WorldCellsLoaded
			--column PhysicsBodiesWaiting --column PhysicsBodiesPending --column PhysicsMaxBodies --column PhysicsStepMs --column PhysicsRecycledContacts
			--column World.Streaming --column Renderer.DeviceFrames)
	set_tests_properties(StrataRuntime.PerfLogCheck PROPERTIES FIXTURES_REQUIRED StrataRuntimePerfLog)
	add_test(NAME StrataRuntime.InvalidPerfLog
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--headless;--frames;5;--perf-log"
			"-DEXPECTED_OUTPUT=--perf-log needs the path of the CSV file to write"
			-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
	set_tests_properties(StrataRuntime.InvalidPerfLog PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	add_test(NAME StrataRuntime.InvalidSaveDirectory
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--headless;--frames;5;--save-directory"
			"-DEXPECTED_OUTPUT=--save-directory needs the folder to keep the game's save files in"
			-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
	set_tests_properties(StrataRuntime.InvalidSaveDirectory PROPERTIES FIXTURES_REQUIRED StrataExportedGame)

	# A generated 6 x 6 world (2,500 entities and 500 static bodies per Ground cell; a quarter in Debug, whose frames are
	# slow) driven headless by its WorldDrive script (StrataTests/Scripts/World), which visits every cell, checks its
	# collision and ends the game: no cell may lack collision, and no frame of the perf log may leave a body waiting for a
	# slot. The frame limit only bounds a drive that never ends.
	if(STRATA_WITH_PHYSICS)
		set(STRATA_WORLD_GAME_DIR "${CMAKE_CURRENT_BINARY_DIR}/WorldGame-$<CONFIG>")
		set(STRATA_WORLD_DRIVE_FRAMES 7200)
		add_test(NAME StrataRuntime.WorldWrite COMMAND StrataTests --strata-test-helper=write-world-game "${STRATA_WORLD_GAME_DIR}"
			"$<IF:$<CONFIG:Debug>,625,2500>" "$<IF:$<CONFIG:Debug>,125,500>")
		set_tests_properties(StrataRuntime.WorldWrite PROPERTIES FIXTURES_SETUP StrataWorldGame LABELS "feature")
		add_test(NAME StrataRuntime.World
			COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataRuntime>"
				"-DARGUMENTS=--game|${STRATA_WORLD_GAME_DIR}/World.stgame|--headless|--frames|${STRATA_WORLD_DRIVE_FRAMES}|--perf-log|${STRATA_WORLD_GAME_DIR}/PerfLog.csv"
				"-DEXPECT=World drive: 36 cells visited, 0 without collision" -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
		set_tests_properties(StrataRuntime.World PROPERTIES FIXTURES_REQUIRED StrataWorldGame FIXTURES_SETUP StrataWorldGamePerfLog LABELS "feature")
		add_test(NAME StrataRuntime.WorldPerfLog
			COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_WORLD_GAME_DIR}/PerfLog.csv" any --nonzero WorldCellsLoaded
				--nonzero World.Streaming --max PhysicsBodiesWaiting 0)
		set_tests_properties(StrataRuntime.WorldPerfLog PROPERTIES FIXTURES_REQUIRED StrataWorldGamePerfLog LABELS "feature")
	endif()

	# The exported game in a window renders a few frames from its camera and saves the last one, which must show the scene:
	# not black, not one color, and the blue box covering at least 1% of it.
	set(STRATA_RUNTIME_SCREENSHOT "${STRATA_EXPORT_TEST_DIR}/RuntimeScreenshot.png")
	add_test(NAME StrataRuntime.Render
		COMMAND "${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" --windowed --frames 10 --screenshot "${STRATA_RUNTIME_SCREENSHOT}")
	set_tests_properties(StrataRuntime.Render PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame FIXTURES_SETUP StrataRuntimeScreenshot)
	add_test(NAME StrataRuntime.RenderCheck COMMAND StrataTests --strata-test-helper=check-image "${STRATA_RUNTIME_SCREENSHOT}" --dominant blue 1)
	set_tests_properties(StrataRuntime.RenderCheck PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataRuntimeScreenshot)
	# --resolution renders in a window of exactly that many pixels, whatever the display's scale; anything but
	# <width>x<height> of whole positive numbers is refused.
	set(STRATA_RUNTIME_RESOLUTION_SCREENSHOT "${STRATA_EXPORT_TEST_DIR}/ResolutionScreenshot.png")
	add_test(NAME StrataRuntime.Resolution
		COMMAND "${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" --resolution 400x250 --frames 10 --screenshot "${STRATA_RUNTIME_RESOLUTION_SCREENSHOT}")
	set_tests_properties(StrataRuntime.Resolution PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame FIXTURES_SETUP StrataRuntimeResolution)
	add_test(NAME StrataRuntime.ResolutionCheck
		COMMAND StrataTests --strata-test-helper=check-image "${STRATA_RUNTIME_RESOLUTION_SCREENSHOT}" --dominant blue 1 --size 400x250)
	set_tests_properties(StrataRuntime.ResolutionCheck PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataRuntimeResolution)
	add_test(NAME StrataRuntime.InvalidResolution
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--frames;5;--resolution;400x0"
			"-DEXPECTED_OUTPUT=--resolution needs the pixels of the window"
			-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
	set_tests_properties(StrataRuntime.InvalidResolution PROPERTIES FIXTURES_REQUIRED StrataExportedGame)
	# --quality draws one run at a named Graphics Quality preset (logged when the game renderer applies it); Custom, unknown
	# names and a headless run, which draws nothing, are refused.
	foreach(quality extreme custom)
		add_test(NAME StrataRuntime.InvalidQuality.${quality}
			COMMAND "${CMAKE_COMMAND}"
				"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--windowed;--frames;5;--quality;${quality}"
				"-DEXPECTED_OUTPUT=--quality needs one of low, medium, high or ultra"
				-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
		set_tests_properties(StrataRuntime.InvalidQuality.${quality} PROPERTIES FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	endforeach()
	add_test(NAME StrataRuntime.QualityHeadless
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--headless;--frames;5;--quality;low"
			"-DEXPECTED_OUTPUT=--quality needs a window"
			-DEXPECTED_RESULT=3 -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
	set_tests_properties(StrataRuntime.QualityHeadless PROPERTIES FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	# This run also says that a game nothing of which asks for ray tracing starts its device without it, and that it asks for
	# clip distances without --no-clip-distances.
	add_test(NAME StrataRuntime.Quality
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--windowed|--resolution|640x360|--frames|30|--quality|ultra"
			"-DEXPECT=Graphics quality: Ultra (--quality)|Graphics device: |Ray tracing was not started, since nothing in the game asked for it"
			"-DREJECT=Ray tracing is switched off|Clip distances are switched off"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.Quality PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	# A player who chose traced reflections in such a game gets the device's ray tracing from the next start on (their saved
	# options, read before anything starts).
	file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/PlayerRayTracing/GraphicsOptions.json" CONTENT
		[=[{ "Options": { "Preset": "Custom", "Reflections": "Traced" }, "Section": { "Id": "Renderer.Quality", "Version": 10 }, "Strata": { "Format": "GraphicsOptions", "Version": 1 } }]=]
		@ONLY)
	add_test(NAME StrataRuntime.PlayerRayTracing
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--windowed|--resolution|640x360|--frames|30|--save-directory|${CMAKE_CURRENT_BINARY_DIR}/PlayerRayTracing"
			"-DEXPECT=Graphics quality: Custom (the player's)" "-DREJECT=Ray tracing was not started"
			"-DREJECT_PATHS=${CMAKE_CURRENT_BINARY_DIR}/PlayerRayTracing/Pipelines.cache"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.PlayerRayTracing PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	# What the graphics driver compiled is kept beside the saves for the next start, but by no run of a number of frames (the
	# one above).
	set(STRATA_PIPELINE_SAVES_DIR "${CMAKE_CURRENT_BINARY_DIR}/PipelineSaves")
	add_test(NAME StrataRuntime.KeepsPipelinesClean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_PIPELINE_SAVES_DIR}")
	set_tests_properties(StrataRuntime.KeepsPipelinesClean PROPERTIES FIXTURES_SETUP StrataRuntimeKeepsPipelinesClean)
	add_test(NAME StrataRuntime.KeepsPipelines
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--windowed|--resolution|640x360|--seconds|1|--save-directory|${STRATA_PIPELINE_SAVES_DIR}"
			"-DEXPECT_PATHS=${STRATA_PIPELINE_SAVES_DIR}/Pipelines.cache"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.KeepsPipelines PROPERTIES LABELS "gpu" TIMEOUT 120
		FIXTURES_REQUIRED "StrataExportedGame;StrataRuntimeKeepsPipelinesClean")
	# --no-ray-tracing makes the device as on a graphics card without ray tracing, which its log says. A run that ends by
	# itself draws the project's quality on every machine, never the one recommended for this one.
	add_test(NAME StrataRuntime.NoRayTracing
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--windowed|--resolution|640x360|--frames|30|--no-ray-tracing"
			"-DEXPECT=Ray tracing is switched off: start without --no-ray-tracing|(the project's)"
			"-DREJECT=Recommended graphics quality|recommended for this graphics card"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.NoRayTracing PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	add_test(NAME StrataRuntime.NoClipDistances
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--windowed|--resolution|640x360|--frames|30|--no-clip-distances"
			"-DEXPECT=Clip distances are switched off (--no-clip-distances)"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.NoClipDistances PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame TIMEOUT 60)
	# In a window the perf log also times rendering and presenting, and its Renderer columns count the device's frames,
	# submissions and swapchains while the frame pacing holds at most its two frames' queries (Tools/Soak.py reads them).
	add_test(NAME StrataRuntime.PerfLogWindowed
		COMMAND "${STRATA_EXPORT_TEST_DIR}/Build/SmokeGame${CMAKE_EXECUTABLE_SUFFIX}" --windowed --frames 10 --perf-log "${STRATA_EXPORT_TEST_DIR}/PerfLogWindowed.csv")
	set_tests_properties(StrataRuntime.PerfLogWindowed PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame FIXTURES_SETUP StrataRuntimePerfLogWindowed)
	add_test(NAME StrataRuntime.PerfLogWindowedCheck
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_EXPORT_TEST_DIR}/PerfLogWindowed.csv" 10 --nonzero Render.Extract --nonzero Render.Submit
			--nonzero Present --nonzero Input --nonzero Renderer.DeviceFrames --nonzero Renderer.CompletedSubmissions --nonzero Renderer.SwapchainCreations
			--nonzero Renderer.FrameNumber --max Renderer.FramesInFlight 2 --max Renderer.PooledFrameQueries 2)
	set_tests_properties(StrataRuntime.PerfLogWindowedCheck PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataRuntimePerfLogWindowed)

	# A game whose start scene has no camera shows a message frame: a screenshot of it fails the run.
	add_test(NAME StrataRuntime.NoCameraScreenshot
		COMMAND "${CMAKE_COMMAND}"
			"-DCOMMAND=${STRATA_EXPORT_TEST_DIR}/BuildNoCamera/SmokeGame${CMAKE_EXECUTABLE_SUFFIX};--windowed;--frames;5;--screenshot;${STRATA_EXPORT_TEST_DIR}/NoCameraScreenshot.png"
			"-DEXPECTED_OUTPUT=The screenshot shows the missing-camera message"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectFailure.cmake")
	set_tests_properties(StrataRuntime.NoCameraScreenshot PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataExportedGame)
endif()

# The real executables with the feature test project: the editor opens a copy of it, loads the feature scripts
# (script.load), lays out and hit-tests its menu (ui.layout, ui.hitTest), steps the feature scene (the command script's
# "expect" conditions require the ball to come to rest on the platform, input.click to click the Play Button and focus the
# Name Field, input.type to edit it, the scripts to run without a crash, and play.stop to restore the scene) and exports it;
# the exported game then runs headless with the scripts. Both must exit cleanly and show that the scripts ran
# (Editor/RunAndExpect.cmake).
if(TARGET StrataEditor AND TARGET StrataRuntime)
	set(STRATA_FEATURE_RUN_DIR "${CMAKE_CURRENT_BINARY_DIR}/FeatureTestRun")
	# @VARIABLES@ first, then the generator expressions (the module's path) per configuration.
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Editor/FeatureCommands.json.in" "${CMAKE_CURRENT_BINARY_DIR}/FeatureCommands.json.configured" @ONLY)
	file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/FeatureCommands-$<CONFIG>.json" INPUT "${CMAKE_CURRENT_BINARY_DIR}/FeatureCommands.json.configured")
	set(STRATA_FEATURE_SCRIPTS_RAN "FeatureTest expected warning: true|Loaded script module 'StrataTestScriptsFeatureTest'")

	add_test(NAME StrataFeatureTest.Clean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_FEATURE_RUN_DIR}")
	set_tests_properties(StrataFeatureTest.Clean PROPERTIES FIXTURES_SETUP StrataFeatureTestClean LABELS "feature")

	add_test(NAME StrataFeatureTest.Copy COMMAND "${CMAKE_COMMAND}" -E copy_directory "${STRATA_FEATURE_TEST_DIR}" "${STRATA_FEATURE_RUN_DIR}/Project")
	set_tests_properties(StrataFeatureTest.Copy PROPERTIES FIXTURES_REQUIRED StrataFeatureTestClean FIXTURES_SETUP StrataFeatureTestProject LABELS "feature")

	# The editor closes once the command script finished (--quit-after-commands: each command answers when its work is
	# done, play.step after its fixed steps and project.export once the game is written) and fails the run if a step
	# failed. The clock bounds the run (TIMEOUT_SECONDS), never a count of frames: --frames 300, five seconds of a headless
	# editor's 60 frames per second, ended a slow CI machine's run while the export was still writing the game.
	add_test(NAME StrataEditor.FeatureTest
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--no-gpu|--no-automation|--quit-after-commands|--project|${STRATA_FEATURE_RUN_DIR}/Project/FeatureTest.stproj|--commands|${CMAKE_CURRENT_BINARY_DIR}/FeatureCommands-$<CONFIG>.json"
			"-DEXPECT=${STRATA_FEATURE_SCRIPTS_RAN}" -DTIMEOUT_SECONDS=600 -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.FeatureTest PROPERTIES FIXTURES_REQUIRED StrataFeatureTestProject FIXTURES_SETUP StrataFeatureTestGame LABELS "feature")
	# An animation graph built through commands only (animgraph.create, addNode, addState, addTransition, setTransition,
	# setEntryState, connect) on its own copy of the feature project, placed on a new entity and played: its state machine
	# enters its entry state and takes the timed transition (animation.info's activeNodes). Then the character recipe of the
	# strata-editor-automation skill on the arm: a clip setup with a Foot sync track, a Move Blend1D and a jump, a masked
	# gesture layer whose any-state transition restarts its state, FootIK with knees, compiled and played in Move. Last,
	# a walker's two steps to the side put into a new graph (clip.analyze, animgraph.useClip) and played.
	set(STRATA_ANIMATION_GRAPH_RUN_DIR "${CMAKE_CURRENT_BINARY_DIR}/AnimationGraphRun")
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Editor/AnimationGraphCommands.json.in" "${CMAKE_CURRENT_BINARY_DIR}/AnimationGraphCommands.json" @ONLY)
	add_test(NAME StrataEditor.AnimationGraphCommands.Clean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_ANIMATION_GRAPH_RUN_DIR}")
	set_tests_properties(StrataEditor.AnimationGraphCommands.Clean PROPERTIES FIXTURES_SETUP StrataAnimationGraphClean LABELS "feature")
	add_test(NAME StrataEditor.AnimationGraphCommands.Copy
		COMMAND "${CMAKE_COMMAND}" -E copy_directory "${STRATA_FEATURE_TEST_DIR}" "${STRATA_ANIMATION_GRAPH_RUN_DIR}/Project")
	set_tests_properties(StrataEditor.AnimationGraphCommands.Copy PROPERTIES FIXTURES_REQUIRED StrataAnimationGraphClean
		FIXTURES_SETUP StrataAnimationGraphProject LABELS "feature")
	add_test(NAME StrataEditor.AnimationGraphCommands
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--no-gpu|--no-automation|--quit-after-commands|--project|${STRATA_ANIMATION_GRAPH_RUN_DIR}/Project/FeatureTest.stproj|--commands|${CMAKE_CURRENT_BINARY_DIR}/AnimationGraphCommands.json"
			"-DEXPECT_PATHS=${STRATA_ANIMATION_GRAPH_RUN_DIR}/Project/Assets/Animations/CommandGraph.stanimator"
			-DTIMEOUT_SECONDS=300 -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.AnimationGraphCommands PROPERTIES FIXTURES_REQUIRED StrataAnimationGraphProject LABELS "feature")
	# RunAndExpect's clock bound stops a program that runs past it and fails the run (StrataEditor.FeatureTest relies on it).
	add_test(NAME StrataEditor.RunAndExpectTimeout
		COMMAND "${CMAKE_COMMAND}" "-DRUN_AND_EXPECT=${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpectTimeout.cmake")
	set_tests_properties(StrataEditor.RunAndExpectTimeout PROPERTIES LABELS "feature" TIMEOUT 100)
	# And its rejected texts (StrataEditor.RayTracingByDefault relies on them).
	add_test(NAME StrataEditor.RunAndExpectReject
		COMMAND "${CMAKE_COMMAND}" "-DRUN_AND_EXPECT=${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpectReject.cmake")
	set_tests_properties(StrataEditor.RunAndExpectReject PROPERTIES LABELS "feature" TIMEOUT 60)

	# The pictures the editor takes by command, of a copy of the feature project of its own (the run above changes its copy),
	# in a window of a fixed size (--window-size): editor.screenshot of the window and of the Inspector, and viewport.capture
	# through the scene's camera, which must report a complete picture. The layout file is the run's, never the user's.
	set(STRATA_FEATURE_CAPTURE_RUN_DIR "${CMAKE_CURRENT_BINARY_DIR}/FeatureCaptureRun")
	set(STRATA_FEATURE_CAPTURE_DIR "${STRATA_FEATURE_CAPTURE_RUN_DIR}/Captures")
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Editor/FeatureCaptureCommands.json.in" "${CMAKE_CURRENT_BINARY_DIR}/FeatureCaptureCommands.json" @ONLY)
	add_test(NAME StrataFeatureCaptures.Clean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_FEATURE_CAPTURE_RUN_DIR}")
	set_tests_properties(StrataFeatureCaptures.Clean PROPERTIES FIXTURES_SETUP StrataFeatureCapturesClean LABELS "feature;gpu")
	add_test(NAME StrataFeatureCaptures.Copy COMMAND "${CMAKE_COMMAND}" -E copy_directory "${STRATA_FEATURE_TEST_DIR}" "${STRATA_FEATURE_CAPTURE_RUN_DIR}/Project")
	set_tests_properties(StrataFeatureCaptures.Copy PROPERTIES FIXTURES_REQUIRED StrataFeatureCapturesClean FIXTURES_SETUP StrataFeatureCapturesProject
		LABELS "feature;gpu")
	add_test(NAME StrataEditor.FeatureCaptures
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--no-automation|--quit-after-commands|--window-size|1280x720|--layout|${STRATA_FEATURE_CAPTURE_RUN_DIR}/Layout.ini|--project|${STRATA_FEATURE_CAPTURE_RUN_DIR}/Project/FeatureTest.stproj|--commands|${CMAKE_CURRENT_BINARY_DIR}/FeatureCaptureCommands.json"
			"-DEXPECT_PATHS=${STRATA_FEATURE_CAPTURE_DIR}/Window.png|${STRATA_FEATURE_CAPTURE_DIR}/Inspector.png|${STRATA_FEATURE_CAPTURE_DIR}/Scene.png"
			-DTIMEOUT_SECONDS=300 -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.FeatureCaptures PROPERTIES FIXTURES_REQUIRED StrataFeatureCapturesProject FIXTURES_SETUP StrataFeatureCaptures
		LABELS "feature;gpu")
	add_test(NAME StrataEditor.FeatureCapturesCheck COMMAND StrataTests --strata-test-helper=check-image "${STRATA_FEATURE_CAPTURE_DIR}/Window.png" --size 1280x720)
	set_tests_properties(StrataEditor.FeatureCapturesCheck PROPERTIES FIXTURES_REQUIRED StrataFeatureCaptures LABELS "feature;gpu")
	add_test(NAME StrataEditor.FeatureCapturesPanelCheck COMMAND StrataTests --strata-test-helper=check-image "${STRATA_FEATURE_CAPTURE_DIR}/Inspector.png")
	set_tests_properties(StrataEditor.FeatureCapturesPanelCheck PROPERTIES FIXTURES_REQUIRED StrataFeatureCaptures LABELS "feature;gpu")

	# The game runs longer than the in-process feature scenario (200 frames), where nothing may end it: its scripts quit only
	# when a test runner asks them to. Its save files go into the build tree (--save-directory), never into the user's data,
	# where the runs of other build trees would meet them. Its log names the project's title and version, and its icon lies
	# next to it.
	add_test(NAME StrataRuntime.FeatureTest
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_FEATURE_RUN_DIR}/Build/FeatureTest${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--headless|--frames|240|--save-directory|${STRATA_FEATURE_RUN_DIR}/Saves"
			"-DEXPECT=${STRATA_FEATURE_SCRIPTS_RAN}|Keeping the game's save files in ${STRATA_FEATURE_RUN_DIR}/Saves|Strata Feature Test 6.1.2.3 (Strata "
			"-DEXPECT_PATHS=${STRATA_FEATURE_RUN_DIR}/Saves|${STRATA_FEATURE_RUN_DIR}/Build/FeatureTest.png" -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.FeatureTest PROPERTIES FIXTURES_REQUIRED StrataFeatureTestGame LABELS "feature")
	# --quality in a window (a headless run refuses it): the runtime hands the preset to the game's graphics options, where the
	# feature scripts read it as the command line's (and say so), and the game renderer draws with it. Overriding the renderer
	# alone would draw the same but leave the scripts reading their own choice.
	add_test(NAME StrataRuntime.FeatureTestQuality
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${STRATA_FEATURE_RUN_DIR}/Build/FeatureTest${CMAKE_EXECUTABLE_SUFFIX}"
			"-DARGUMENTS=--windowed|--resolution|640x360|--frames|240|--quality|low|--save-directory|${STRATA_FEATURE_RUN_DIR}/SavesQuality"
			"-DEXPECT=FeatureTest graphics: the command line fixes the preset (Low) over the player's choice|Graphics quality: Low (--quality)"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataRuntime.FeatureTestQuality PROPERTIES FIXTURES_REQUIRED StrataFeatureTestGame LABELS "feature;gpu" TIMEOUT 300)
endif()

# A game's script workflow through the real editor and runtime, as an agent drives it (see Editor/ScriptsEndToEnd.cmake):
# create a project, write a script, script.build, script.add, play, export, run the game headless. Like
# StrataScriptCore.Package it needs CMake and the compiler at test time.
if(TARGET StrataEditor AND TARGET StrataRuntime)
	if(WIN32)
		set(STRATA_SCRIPT_MODULE_SUFFIX ".dll")
	elseif(APPLE)
		set(STRATA_SCRIPT_MODULE_SUFFIX ".dylib")
	else()
		set(STRATA_SCRIPT_MODULE_SUFFIX ".so")
	endif()
	add_test(NAME StrataEditor.Scripts
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/ScriptsEndToEnd/$<CONFIG>"
			"-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScriptProject/Greeter.cpp"
			"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
			"-DMODULE_SUFFIX=${STRATA_SCRIPT_MODULE_SUFFIX}"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScriptsEndToEnd.cmake")
	set_tests_properties(StrataEditor.Scripts PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain)

	# The installed layout a release archive holds (CMake/StrataPackaging.cmake): installed into a fresh prefix, its editor
	# creates a project, builds its scripts with the installed SDK and the toolchain it finds on this machine, plays and
	# exports it, and the exported game runs headless (see Editor/InstallEndToEnd.cmake). Like StrataEditor.Scripts it needs
	# CMake and the compiler at test time.
	if(TARGET StrataCLI)
		add_test(NAME StrataEditor.Install
			COMMAND "${CMAKE_COMMAND}"
				"-DBUILD_DIR=${PROJECT_BINARY_DIR}"
				"-DCONFIG=$<CONFIG>"
				"-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
				"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/InstallEndToEnd/$<CONFIG>"
				"-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScriptProject/Greeter.cpp"
				"-DVERSION=${PROJECT_VERSION}"
				"-DMANUAL_TOOL=$<TARGET_FILE:StrataManualTool>"
				"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
				"-DMODULE_SUFFIX=${STRATA_SCRIPT_MODULE_SUFFIX}"
				-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/InstallEndToEnd.cmake")
		set_tests_properties(StrataEditor.Install PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain)
	endif()

	# The sample projects (Samples/<Directory>), each played through the real editor by its command script (scripts built,
	# simulated input, "expect" and "until" checks), exported full and pruned, and both games run headless
	# (Editor/SampleProject.cmake). Messages a run may log are listed with their reasons; any other warning fails it.
	# Tetris: moves from its fixed piece sequence clear a line (checked on the HUD), gravity ends the game, it restarts.
	add_test(NAME StrataEditor.Tetris
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DSAMPLE_DIR=${PROJECT_SOURCE_DIR}/Samples/Tetris"
			"-DPROJECT_FILE=Tetris.stproj"
			"-DGAME=Tetris"
			"-DCOMMANDS=${CMAKE_CURRENT_SOURCE_DIR}/Editor/TetrisCommands.json.in"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Samples/Tetris/$<CONFIG>"
			"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
			"-DEDITOR_EXPECT=Tetris: new game with seed 60|Tetris: cleared 1 line; score 209, lines 1, level 2|Tetris: game over|Tetris: new game with seed 61"
			"-DGAME_EXPECT=Loaded script module 'TetrisScripts'|Tetris: new game with seed 60|Tetris: piece 1 is J, next I"
			# A fresh copy has never built its scripts: opening its scene says so, and play.start builds them.
			"-DALLOWED_MESSAGES=\\[warning\\] App: The scripts of 'Tetris' are not built yet"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SampleProject.cmake")
	set_tests_properties(StrataEditor.Tetris PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain)
	# The Physics Playground: about 600 bodies settle (a tower, a pyramid, 500 balls), ghosts sink through the balls to the pit's
	# floor (their layers do not collide), the domino run falls, the goal counts what the funnel feeds it, a shot flies along
	# the view, a hot reload keeps the fields, R resets the scene and a pour of 100 balls stays in the pit (balls spawned
	# overlapping would be thrown over its walls); the checks run paused, so "until" waits in exact steps.
	# The exported games run the demo by themselves.
	add_test(NAME StrataEditor.PhysicsPlayground
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DSAMPLE_DIR=${PROJECT_SOURCE_DIR}/Samples/PhysicsPlayground"
			"-DPROJECT_FILE=PhysicsPlayground.stproj"
			"-DGAME=PhysicsPlayground"
			# Debug runs only the pruned game: the full one runs the same scripts (Release, Dist and the other platforms run both).
			"-DGAME_RUNS=$<IF:$<CONFIG:Debug>,pruned,full|pruned>"
			"-DCOMMANDS=${CMAKE_CURRENT_SOURCE_DIR}/Editor/PhysicsPlaygroundCommands.json.in"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Samples/PhysicsPlayground/$<CONFIG>"
			"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
			"-DEDITOR_EXPECT=Playground: 615 bodies|Playground: domino run complete|Playground: goal scored|Playground: scripts reloaded (1)|Playground: reset"
			"-DGAME_EXPECT=Loaded script module 'PhysicsPlaygroundScripts'|Playground: 615 bodies|Playground: domino run complete|Playground: goal scored"
			"-DGAME_FRAMES=900"
			# A fresh copy has never built its scripts: opening its scene says so, and play.start builds them.
			"-DALLOWED_MESSAGES=\\[warning\\] App: The scripts of 'PhysicsPlayground' are not built yet"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SampleProject.cmake")
	set_tests_properties(StrataEditor.PhysicsPlayground PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain
		FIXTURES_SETUP StrataPhysicsPlaygroundExport)
	# The exported Playground in a window: its demo plays for ten seconds of game time (--seconds, however many frames that
	# takes), the last frame shows the arena, and its physics took time (Scene.Physics in the perf log). A run that ends after
	# game time never ends while the game cannot play (a start scene that never finishes loading, a paused game), so the
	# windowed sample runs have timeouts (six to ten times their Debug length here).
	set(STRATA_PLAYGROUND_DIR "${CMAKE_CURRENT_BINARY_DIR}/Samples/PhysicsPlayground/$<CONFIG>")
	add_test(NAME StrataRuntime.PhysicsPlaygroundWindowed
		COMMAND "${STRATA_PLAYGROUND_DIR}/Build/PhysicsPlayground${CMAKE_EXECUTABLE_SUFFIX}" --resolution 1280x720 --seconds 10
			--screenshot "${STRATA_PLAYGROUND_DIR}/Windowed.png" --perf-log "${STRATA_PLAYGROUND_DIR}/Windowed.csv" --save-directory "${STRATA_PLAYGROUND_DIR}/WindowedSaves")
	set_tests_properties(StrataRuntime.PhysicsPlaygroundWindowed PROPERTIES LABELS "gpu" TIMEOUT 150 FIXTURES_REQUIRED StrataPhysicsPlaygroundExport
		FIXTURES_SETUP StrataPhysicsPlaygroundWindowed)
	add_test(NAME StrataRuntime.PhysicsPlaygroundWindowedImage COMMAND StrataTests --strata-test-helper=check-image "${STRATA_PLAYGROUND_DIR}/Windowed.png" --size 1280x720)
	set_tests_properties(StrataRuntime.PhysicsPlaygroundWindowedImage PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataPhysicsPlaygroundWindowed)
	add_test(NAME StrataRuntime.PhysicsPlaygroundWindowedPerf
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_PLAYGROUND_DIR}/Windowed.csv" any --nonzero Scene.Physics --nonzero GPU.TAA)
	set_tests_properties(StrataRuntime.PhysicsPlaygroundWindowedPerf PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataPhysicsPlaygroundWindowed)
	# The Open World: a streamed island (a world of three layers over 97 terrain tiles in the persistent scene, 20,000 props,
	# 30 foxes, five camps). The explorer streams cells in, walks on the terrain, teleports 500 m once the cells and the ground
	# there are in, a fox wanders and the campfires light at dusk; the exported games fly the tour over cooked cells, their
	# perf logs showing cells loaded, streaming at work, no body waiting at the physics world's growth limit and none still
	# waiting for its collider at the end (the terrain's 97 mesh colliders cook in the first frames, the simulation holding).
	add_test(NAME StrataEditor.OpenWorld
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DSAMPLE_DIR=${PROJECT_SOURCE_DIR}/Samples/OpenWorld"
			"-DPROJECT_FILE=OpenWorld.stproj"
			"-DGAME=OpenWorld"
			# Debug runs only the pruned game: the full one runs the same scripts (Release, Dist and the other platforms run both).
			"-DGAME_RUNS=$<IF:$<CONFIG:Debug>,pruned,full|pruned>"
			"-DCOMMANDS=${CMAKE_CURRENT_SOURCE_DIR}/Editor/OpenWorldCommands.json.in"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Samples/OpenWorld/$<CONFIG>"
			"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
			"-DEDITOR_EXPECT=OpenWorld: walking|OpenWorld: arrived at Teleport3|OpenWorld: campfires lit"
			"-DGAME_EXPECT=Loaded script module 'OpenWorldScripts'|OpenWorld: tour started|OpenWorld: tour reached waypoint 8"
			"-DGAME_FRAMES=1800"
			"-DPERF_LOG=ON"
			"-DPERF_CHECKER=$<TARGET_FILE:StrataTests>"
			"-DPERF_CHECK=--nonzero|WorldCellsLoaded|--nonzero|World.Streaming|--max|PhysicsBodiesWaiting|0|--last-max|PhysicsBodiesPending|0"
			# A fresh copy has never built its scripts: opening its scene says so, and play.start builds them.
			"-DALLOWED_MESSAGES=\\[warning\\] App: The scripts of 'OpenWorld' are not built yet"
			# On CI's runners the editor's play copy loads and cooks the terrain's 97 mesh colliders while the start's cells
			# stream in, and the paused game's waits for the cells step it, so its simulation may start after physics' 10 s
			# (of simulation time) without some of them. Nothing falls meanwhile: the explorer flies until a ray finds the
			# ground under it, and the regression waits for every body to be built (physics.stats' pendingOther 0) before it
			# walks. The exported games load the island before it plays and must not need this.
			"-DEDITOR_ALLOWED_MESSAGES=\\[warning\\] Strata: Physics: scene 'Island' starts simulating after waiting 10 s for meshes"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SampleProject.cmake")
	set_tests_properties(StrataEditor.OpenWorld PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain FIXTURES_SETUP StrataOpenWorldExport)
	# In a window at 1920 x 1080 with a small texture budget (mip streaming under pressure), for 30 s of game time (--seconds,
	# however fast the frames come: the 24 s tour has ended over the island in the morning of a 600 s day that begins at 9:00):
	# the island fills the lower half of the picture (its grass at least 5% of the pixels, green by more than 30 codes: Filmic
	# shows it at its own chroma, about 36 to 40 codes above red and blue; the sky and the teal trees have none), and the
	# perf log shows cells loaded, streaming and the GPU at work (TAA,
	# and the shadow views of the lantern, which the tour sees in its first two seconds), no body waiting at the growth limit
	# and none left waiting for its collider at the end.
	set(STRATA_OPEN_WORLD_DIR "${CMAKE_CURRENT_BINARY_DIR}/Samples/OpenWorld/$<CONFIG>")
	add_test(NAME StrataRuntime.OpenWorldWindowed
		COMMAND "${STRATA_OPEN_WORLD_DIR}/Build/OpenWorld${CMAKE_EXECUTABLE_SUFFIX}" --resolution 1920x1080 --seconds 30 --asset-budget-mb 128
			--screenshot "${STRATA_OPEN_WORLD_DIR}/Windowed.png" --perf-log "${STRATA_OPEN_WORLD_DIR}/Windowed.csv"
			--save-directory "${STRATA_OPEN_WORLD_DIR}/WindowedSaves")
	set_tests_properties(StrataRuntime.OpenWorldWindowed PROPERTIES LABELS "gpu" TIMEOUT 300 FIXTURES_REQUIRED StrataOpenWorldExport
		FIXTURES_SETUP StrataOpenWorldWindowed)
	add_test(NAME StrataRuntime.OpenWorldWindowedImage
		COMMAND StrataTests --strata-test-helper=check-image "${STRATA_OPEN_WORLD_DIR}/Windowed.png" --size 1920x1080 --dominant green 5 --margin 30)
	set_tests_properties(StrataRuntime.OpenWorldWindowedImage PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataOpenWorldWindowed)
	add_test(NAME StrataRuntime.OpenWorldWindowedPerf
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_OPEN_WORLD_DIR}/Windowed.csv" any --nonzero WorldCellsLoaded
			--nonzero World.Streaming --nonzero GPUBusyMs --nonzero GPU.TAA --nonzero LocalShadowViewsDrawn --max PhysicsBodiesWaiting 0
			--last-max PhysicsBodiesPending 0)
	set_tests_properties(StrataRuntime.OpenWorldWindowedPerf PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataOpenWorldWindowed)
	# The editor with a GPU at the start: the GPU-driven path draws thousands of instances in a few indirect commands.
	add_test(NAME StrataEditor.OpenWorldRender
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--headless|--no-automation|--quit-after-commands|--frames|36000|--project|${STRATA_OPEN_WORLD_DIR}/Project|--commands|${CMAKE_CURRENT_SOURCE_DIR}/Editor/OpenWorldRenderCommands.json"
			"-DEXPECT=Command script finished (" -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.OpenWorldRender PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataOpenWorldExport)
	# High Desert Outpost: its six probe stations are found, and the tour (four times faster, started with T once every
	# collider is built) shows shot 1 at dawn with the dawn probes on, switches to the golden ones for shot 2 (the dawn ones
	# off a second later) and reaches its sixth shot at dusk with the fire lit; W takes over, the walk covers 2.5 m at eye
	# height over the ground, Tab flies up, the photo mode's time slider snaps the stations to Golden, its Quality row sets
	# Medium (then reset) and bookmark 3 flies to the oil tank; the exported games start the tour from the cooked pack, the
	# pruned one with every capture the inactive stations name.
	add_test(NAME StrataEditor.Showcase
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DSAMPLE_DIR=${PROJECT_SOURCE_DIR}/Samples/Showcase"
			"-DPROJECT_FILE=Showcase.stproj"
			"-DGAME=Showcase"
			# Debug runs only the pruned game: the full one runs the same scripts (Release, Dist and the other platforms run both).
			"-DGAME_RUNS=$<IF:$<CONFIG:Debug>,pruned,full|pruned>"
			"-DCOMMANDS=${CMAKE_CURRENT_SOURCE_DIR}/Editor/ShowcaseCommands.json.in"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Samples/Showcase/$<CONFIG>"
			"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
			"-DEDITOR_EXPECT=Showcase: stations ready (found 6|Showcase: tour started|Showcase: shot 1 (dawn vista)|Showcase: shot 6 (dusk)|Showcase: tour taken over|Showcase: walking|Showcase: flying|Showcase: photo mode on|Showcase: graphics preset Medium|Showcase: bookmark 3"
			"-DGAME_EXPECT=Loaded script module 'ShowcaseScripts'|Showcase: stations ready (found 6|Showcase: tour started|Showcase: shot 2"
			# The tour's shot 2 starts about 15 s into the game (the loading scene, the stations' wait, shot 1's 14 s): 1800
			# frames are 30 s of the headless game's steps.
			"-DGAME_FRAMES=1800"
			# A fresh copy has never built its scripts: opening its scene says so, and play.start builds them. Poly Haven's
			# covered_car uses KHR_materials_specular, which the importer leaves out (GltfImporter.cpp's supported extensions):
			# its import says so, and the car's paint keeps the base material's specular.
			"-DALLOWED_MESSAGES=\\[warning\\] App: The scripts of 'Showcase' are not built yet|\\[warning\\] Strata: Import 'Scans/covered_car_1k/covered_car_1k.gltf': Not imported: extension KHR_materials_specular"
			# On CI's runners the editor's play copy cooks the 36 terrain tiles', the apron's and the props' mesh colliders while
			# the paused game's waits step it, so its simulation may start after physics' 10 s (of simulation time) without some
			# of them. Nothing falls meanwhile (the scene has no dynamic body; the walk stands on rays), and the regression waits
			# for every body to be built (physics.stats' pendingOther 0) before it plays the tour.
			"-DEDITOR_ALLOWED_MESSAGES=\\[warning\\] Strata: Physics: scene 'Outpost' starts simulating after waiting 10 s for meshes"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SampleProject.cmake")
	set_tests_properties(StrataEditor.Showcase PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain FIXTURES_SETUP StrataShowcaseExport)
	set(STRATA_SHOWCASE_DIR "${CMAKE_CURRENT_BINARY_DIR}/Samples/Showcase/$<CONFIG>")
	# In a window at 1280 x 720 for 22 s of game time: shot 2, the bus's side in the golden light, 7 s into its 14 (its start
	# came 15 s after the game's first log line in three Release runs here, the loading scene and the stations' wait
	# included); the bus's paint and rust make at least 14% of the pixels red by more than 30 codes (29.6% measured), and
	# the perf log shows the GPU at work in the passes the shots rest on.
	add_test(NAME StrataRuntime.ShowcaseWindowed
		COMMAND "${STRATA_SHOWCASE_DIR}/Build/Showcase${CMAKE_EXECUTABLE_SUFFIX}" --resolution 1280x720 --seconds 22
			--screenshot "${STRATA_SHOWCASE_DIR}/Windowed.png" --perf-log "${STRATA_SHOWCASE_DIR}/Windowed.csv"
			--save-directory "${STRATA_SHOWCASE_DIR}/WindowedSaves")
	set_tests_properties(StrataRuntime.ShowcaseWindowed PROPERTIES LABELS "gpu" TIMEOUT 300 FIXTURES_REQUIRED StrataShowcaseExport
		FIXTURES_SETUP StrataShowcaseWindowed)
	add_test(NAME StrataRuntime.ShowcaseWindowedImage
		COMMAND StrataTests --strata-test-helper=check-image "${STRATA_SHOWCASE_DIR}/Windowed.png" --size 1280x720 --dominant red 14 --margin 30)
	set_tests_properties(StrataRuntime.ShowcaseWindowedImage PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataShowcaseWindowed)
	add_test(NAME StrataRuntime.ShowcaseWindowedPerf
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_SHOWCASE_DIR}/Windowed.csv" any --nonzero GPUBusyMs
			--nonzero GPU.TAA --nonzero GPU.Reflections --nonzero GPU.Shadows --nonzero GPU.Aerial)
	set_tests_properties(StrataRuntime.ShowcaseWindowedPerf PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataShowcaseWindowed)
	# The six shots rendered by a headless editor on the exported project at their times of day: nothing pending, the dawn
	# cascades reach 550 m, the lean-to in the hut's dawn shadow lit by the yard's probe, not the dark hut's (12.5 EV against
	# 10.1 when the hut's box reached over it), the hut's interior a third or less of the yard's light
	# (StrataTests/Editor/ShowcaseRenderCommands.json; the yard's 14.0 EV is the graybox's measurement, 14.03 again after the
	# probes were baked without the sun's disk, measured again by every change of the yard's light).
	add_test(NAME StrataEditor.ShowcaseRender
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--headless|--no-automation|--quit-after-commands|--frames|36000|--project|${STRATA_SHOWCASE_DIR}/Project|--commands|${CMAKE_CURRENT_SOURCE_DIR}/Editor/ShowcaseRenderCommands.json"
			"-DEXPECT=Command script finished (" -P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.ShowcaseRender PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataShowcaseExport)
	# The tours' frames (Release and Dist, PerfGPU.Samples): the Open World at 1920 x 1080 and the showcase at 2560 x 1440,
	# High and Ultra, each exported game started once per attempt; and the First Person Kit's demo, at High at 3840 x 2160 with
	# global illumination and at 2560 x 1440 without, and at Medium at 3840 x 2160, whose games the tests export themselves
	# (Perf/FirstPersonDemo.h). The timeout leaves room for that export's own 20 minutes and for every metric's three attempts, so the
	# test reports what hung.
	add_test(NAME StrataTests.PerfGPU.Samples
		COMMAND StrataTests --test-suite=PerfGPU.Samples* --no-intro=true
		CONFIGURATIONS Release Dist
		WORKING_DIRECTORY "$<TARGET_FILE_DIR:StrataTests>")
	set_tests_properties(StrataTests.PerfGPU.Samples PROPERTIES LABELS "perf;gpu" RUN_SERIAL TRUE TIMEOUT 3600
		FIXTURES_REQUIRED "StrataOpenWorldExport;StrataShowcaseExport;StrataPerfResults"
		ENVIRONMENT "STRATA_OPEN_WORLD_GAME=${STRATA_OPEN_WORLD_DIR}/Build/OpenWorld${CMAKE_EXECUTABLE_SUFFIX};STRATA_SHOWCASE_GAME=${CMAKE_CURRENT_BINARY_DIR}/Samples/Showcase/$<CONFIG>/Build/Showcase${CMAKE_EXECUTABLE_SUFFIX}")
	# The Third-Person Adventure: the main menu's Play loads the course (Game::LoadScene); the robot walks where the camera looks
	# (its animator in Walk or Run while it moves, Idle after), with W and, back at its start, with the left stick pushed
	# forward (its input actions; neither walk reaches the first coin, so the coin it collects later is its first), the right
	# stick pushed up looks up, its feet pass over the notch where four of the island's blocks meet, and it jumps, pushes the crate, collects a coin, pauses at time scale 0 and saves a setting
	# from the pause menu, and completes the course at the goal. The exported games wait in the main menu until its attract
	# mode loads the course from the cooked pack, behind the loading scene, and walks to a coin.
	add_test(NAME StrataEditor.ThirdPerson
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DSAMPLE_DIR=${PROJECT_SOURCE_DIR}/Samples/ThirdPerson"
			"-DPROJECT_FILE=ThirdPerson.stproj"
			"-DGAME=ThirdPerson"
			# Debug runs only the pruned game: the full one runs the same scripts (Release, Dist and the other platforms run both).
			"-DGAME_RUNS=$<IF:$<CONFIG:Debug>,pruned,full|pruned>"
			"-DCOMMANDS=${CMAKE_CURRENT_SOURCE_DIR}/Editor/ThirdPersonCommands.json.in"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Samples/ThirdPerson/$<CONFIG>"
			"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
			"-DEDITOR_EXPECT=ThirdPerson: main menu ready|ThirdPerson: starting the course|ThirdPerson: course loaded (12 coins)|ThirdPerson: coin 1 of 12|ThirdPerson: paused|ThirdPerson: settings saved|ThirdPerson: resumed|ThirdPerson: course complete in"
			"-DGAME_EXPECT=Loaded script module 'ThirdPersonScripts'|ThirdPerson: main menu ready|ThirdPerson: attract mode|ThirdPerson: course loaded (12 coins, attract mode)|ThirdPerson: coin 1 of 12"
			"-DGAME_FRAMES=1800"
			# A fresh copy has never built its scripts: opening its scene says so, and play.start builds them. The robot's three
			# facial expressions are morph targets, which the glTF importer skips (its face stays neutral).
			"-DALLOWED_MESSAGES=\\[warning\\] App: The scripts of 'ThirdPerson' are not built yet|\\[warning\\] Strata: Import 'Models/Robot/RobotExpressive.glb': Not imported: morph target"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SampleProject.cmake")
	set_tests_properties(StrataEditor.ThirdPerson PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain FIXTURES_SETUP StrataThirdPersonExport)
	# The exported game in a window for five seconds of game time (--seconds: the attract mode starts after ten, however many
	# frames they take): its main menu, the robot dancing on its island under the title and the menu; the perf log shows the
	# robot's animation, the menu's UI (its scene system and its pass) and the GPU at work (its TAA and screen-space
	# reflections).
	set(STRATA_THIRD_PERSON_DIR "${CMAKE_CURRENT_BINARY_DIR}/Samples/ThirdPerson/$<CONFIG>")
	add_test(NAME StrataRuntime.ThirdPersonWindowed
		COMMAND "${STRATA_THIRD_PERSON_DIR}/Build/ThirdPerson${CMAKE_EXECUTABLE_SUFFIX}" --resolution 1280x720 --seconds 5
			--screenshot "${STRATA_THIRD_PERSON_DIR}/Windowed.png" --perf-log "${STRATA_THIRD_PERSON_DIR}/Windowed.csv"
			--save-directory "${STRATA_THIRD_PERSON_DIR}/WindowedSaves")
	set_tests_properties(StrataRuntime.ThirdPersonWindowed PROPERTIES LABELS "gpu" TIMEOUT 60 FIXTURES_REQUIRED StrataThirdPersonExport
		FIXTURES_SETUP StrataThirdPersonWindowed)
	add_test(NAME StrataRuntime.ThirdPersonWindowedImage
		COMMAND StrataTests --strata-test-helper=check-image "${STRATA_THIRD_PERSON_DIR}/Windowed.png" --size 1280x720)
	set_tests_properties(StrataRuntime.ThirdPersonWindowedImage PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataThirdPersonWindowed)
	add_test(NAME StrataRuntime.ThirdPersonWindowedPerf
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_THIRD_PERSON_DIR}/Windowed.csv" any --nonzero Scene.Animation
			--nonzero Scene.UI --nonzero Render.UI --nonzero GPUBusyMs --nonzero GPU.TAA --nonzero GPU.Reflections)
	set_tests_properties(StrataRuntime.ThirdPersonWindowedPerf PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataThirdPersonWindowed)
	# The same game for a player who switched vsync off: its scripts apply that in their first update, and the frame of that
	# update is drawn with it (GraphicsModule::FollowWindow), so its swapchain is made in the very frame the window changes.
	file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Samples/ThirdPersonOptions/$<CONFIG>/settings.json.save"
		CONTENT "{\n\t\"MasterVolume\": 0.0,\n\t\"Fullscreen\": false,\n\t\"VSync\": false\n}\n")
	add_test(NAME StrataRuntime.ThirdPersonOptions
		COMMAND "${STRATA_THIRD_PERSON_DIR}/Build/ThirdPerson${CMAKE_EXECUTABLE_SUFFIX}" --resolution 640x360 --seconds 1
			--perf-log "${STRATA_THIRD_PERSON_DIR}/Options.csv" --save-directory "${CMAKE_CURRENT_BINARY_DIR}/Samples/ThirdPersonOptions/$<CONFIG>")
	set_tests_properties(StrataRuntime.ThirdPersonOptions PROPERTIES LABELS "gpu" TIMEOUT 60 FIXTURES_REQUIRED StrataThirdPersonExport
		FIXTURES_SETUP StrataThirdPersonOptions)
	add_test(NAME StrataRuntime.ThirdPersonOptionsFrame
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_THIRD_PERSON_DIR}/Options.csv" any
			--together Window.Changes Renderer.SwapchainCreations)
	set_tests_properties(StrataRuntime.ThirdPersonOptionsFrame PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataThirdPersonOptions)
	# The First Person Kit: its main menu opens the settings (closed with Esc; a graphics preset chosen and reset) and plays
	# the level; there the player walks with W, runs, walks with the left stick, aims at the ground and a wall (no prompt),
	# looks with the right stick and then picks up and drops a crate with the gamepad's X (the prompts name the pad's
	# controls), jumps (and again from a press just before landing), looks with the mouse, picks up a crate with E (the
	# prompt and the HUD's hint name it) and carries it level, keeps nothing on the "Held" layer through a hot reload, picks
	# it up again and throws it (it sounds as it lands), finds the barrel too heavy and the door locked, pulls the lever
	# that unlocks the door, opens it and walks in, pulls the lever back (the door shuts and locks), respawns by holding R
	# (a tap does nothing) and by falling, pauses at time scale 0 with the cursor free, moves a slider (saved once it
	# rests), inverts the look, cancels a rebinding with Esc and with B, is refused a control Throw uses, rebinds Jump to F
	# with its gamepad binding kept, resets the controls, resumes, restarts, reads the saved settings after a reload and
	# goes back to the main menu, which has a save now: under the project's title, Continue puts the player back; there the
	# lever and the door are opened, a crate moved, a barrel deleted and the game saved by walking into the save point (the
	# HUD says so, for a moment), and after more changes left without saving, Continue brings back the save point's state,
	# its respawn place too, as the pause menu's Restart does and a later session after Quit; New Game asks (Back, Esc and
	# Start Over answer), then starts the level as it was made. The demo then plays the level by itself, saves nothing and
	# comes back. After the exports, the kit's prefabs go into scenes of their own as its README says: a new
	# scene with the Player, Pause Menu and Settings Menu prefabs, and a main menu from the Main Menu prefab whose
	# FirstScene names it; Play there loads the level, whose own camera gives way to the player's (no longer primary, its
	# listener off, its entity active) and which gets the HUD the player brings, Esc pauses, Settings opens, a rebinding
	# applies (the new key jumps), Resume, and Main Menu goes back; with the player's TakeOverView unticked the scene's
	# camera stays primary. That level saves too, with the kit's Save Game and Save Point; then a damaged save, a save whose
	# level is gone, a scene without a file and one without a player each say what is wrong. The exported games find a damaged
	# save, which they name and leave as it is, and wait in the main menu until the demo plays the level from their packs: the
	# lever, the door, the room.
	add_test(NAME StrataEditor.FirstPerson
		COMMAND "${CMAKE_COMMAND}"
			"-DEDITOR=$<TARGET_FILE:StrataEditor>"
			"-DSAMPLE_DIR=${PROJECT_SOURCE_DIR}/Samples/FirstPerson"
			"-DPROJECT_FILE=FirstPerson.stproj"
			"-DGAME=FirstPerson"
			# Debug runs only the pruned game: the full one runs the same scripts (Release, Dist and the other platforms run both).
			"-DGAME_RUNS=$<IF:$<CONFIG:Debug>,pruned,full|pruned>"
			"-DCOMMANDS=${CMAKE_CURRENT_SOURCE_DIR}/Editor/FirstPersonCommands.json.in"
			"-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Samples/FirstPerson/$<CONFIG>"
			"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
			"-DEDITOR_EXPECT=FirstPerson: main menu ready|FirstPerson: settings open|FirstPerson: starting the game|FirstPerson: the player is ready|FirstPerson: picked up Crate 2|FirstPerson: dropped Crate 2|FirstPerson: dropped Crate (the scripts were reloaded)|FirstPerson: threw Crate|FirstPerson: Door is locked|FirstPerson: Lever is on|FirstPerson: Door is unlocked|FirstPerson: Door opens|FirstPerson: Lever is off|FirstPerson: respawned (2)|FirstPerson: paused|FirstPerson: settings saved|FirstPerson: Mouse/Left is already Throw's|FirstPerson: Jump bound to Key/F|FirstPerson: controls reset|FirstPerson: resumed|FirstPerson: restart|FirstPerson: back to the main menu|FirstPerson: game saved|FirstPerson: continuing the game|FirstPerson: the saved game goes on|FirstPerson: back to the last save|FirstPerson: demo starts|FirstPerson: demo over|FirstPerson: this level has no Demo Tour|FirstPerson: the player's camera takes over from Main Camera|FirstPerson: the saved game cannot go on|FirstPerson: nothing is saved in a scene that has no file yet|FirstPerson: Save Game finds no player"
			"-DGAME_EXPECT=Loaded script module 'FirstPersonScripts'|FirstPerson: the saved game cannot be opened|FirstPerson: main menu ready|FirstPerson: demo starts|FirstPerson: the player is ready|FirstPerson: Lever is on|FirstPerson: Door is unlocked|FirstPerson: Door opens|FirstPerson: demo over"
			# The demo starts after 10 seconds in the main menu and takes about 15.
			"-DGAME_FRAMES=2400"
			# The exported games find a save that is none (a damaged file): the menu says so, and the demo leaves it as it is.
			"-DGAME_SAVES=${CMAKE_CURRENT_SOURCE_DIR}/Editor/FirstPersonSaves"
			# A fresh copy has never built its scripts: opening its scene says so, and play.start builds them. The commands
			# continue a save whose level was deleted, save in a scene without a file, play one without a player and start the demo
			# in a level without a tour; the games find the damaged save.
			"-DALLOWED_MESSAGES=\\[warning\\] App: The scripts of 'FirstPerson' are not built yet|FirstPerson: the saved game cannot be opened"
			"-DEDITOR_ALLOWED_MESSAGES=LoadScene [(]called by script 'MainMenu' on entity 'Main Menu'[)]: asset [0-9A-F]+ is not a scene|FirstPerson: the saved game cannot go on|FirstPerson: nothing is saved in a scene that has no file yet|FirstPerson: Save Game finds no player|FirstPerson: this level has no Demo Tour"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SampleProject.cmake")
	set_tests_properties(StrataEditor.FirstPerson PROPERTIES LABELS "package" TIMEOUT 1800 RESOURCE_LOCK toolchain FIXTURES_SETUP StrataFirstPersonExport)
	# The exported game in a window for three seconds: its main menu in the lamp-lit room; the perf log shows the menu's UI (its
	# scene system and its pass) and the GPU at work.
	set(STRATA_FIRST_PERSON_DIR "${CMAKE_CURRENT_BINARY_DIR}/Samples/FirstPerson/$<CONFIG>")
	add_test(NAME StrataRuntime.FirstPersonWindowed
		COMMAND "${STRATA_FIRST_PERSON_DIR}/Build/FirstPerson${CMAKE_EXECUTABLE_SUFFIX}" --resolution 1280x720 --seconds 3
			--screenshot "${STRATA_FIRST_PERSON_DIR}/Windowed.png" --perf-log "${STRATA_FIRST_PERSON_DIR}/Windowed.csv"
			--save-directory "${STRATA_FIRST_PERSON_DIR}/WindowedSaves")
	set_tests_properties(StrataRuntime.FirstPersonWindowed PROPERTIES LABELS "gpu" TIMEOUT 60 FIXTURES_REQUIRED StrataFirstPersonExport
		FIXTURES_SETUP StrataFirstPersonWindowed)
	add_test(NAME StrataRuntime.FirstPersonWindowedImage
		COMMAND StrataTests --strata-test-helper=check-image "${STRATA_FIRST_PERSON_DIR}/Windowed.png" --size 1280x720)
	set_tests_properties(StrataRuntime.FirstPersonWindowedImage PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataFirstPersonWindowed)
	add_test(NAME StrataRuntime.FirstPersonWindowedPerf
		COMMAND StrataTests --strata-test-helper=check-perf-log "${STRATA_FIRST_PERSON_DIR}/Windowed.csv" any --nonzero Scene.UI
			--nonzero Render.UI --nonzero GPUBusyMs)
	set_tests_properties(StrataRuntime.FirstPersonWindowedPerf PROPERTIES LABELS "gpu" FIXTURES_REQUIRED StrataFirstPersonWindowed)
endif()

# input.sequence through the real editor (Editor/InputSequenceCommands.json.in, on a copy of the feature project): the same
# sequence of input walks the API module's KeyboardWalker exactly 1.5 m (W held for 30 steps), makes it jump once and
# leaves a falling ball at the same height headless (60 frames per second) and in a window (an unthrottled --frames run,
# where the window's own input must not override the simulated keys), as it runs one fixed step per frame.
if(TARGET StrataEditor)
	set(STRATA_INPUT_SEQUENCE_DIR "${CMAKE_CURRENT_BINARY_DIR}/InputSequenceRun")
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Editor/InputSequenceCommands.json.in" "${CMAKE_CURRENT_BINARY_DIR}/InputSequenceCommands.json.configured" @ONLY)
	file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/InputSequenceCommands-$<CONFIG>.json" INPUT "${CMAKE_CURRENT_BINARY_DIR}/InputSequenceCommands.json.configured")

	add_test(NAME StrataEditor.InputSequenceClean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${STRATA_INPUT_SEQUENCE_DIR}")
	set_tests_properties(StrataEditor.InputSequenceClean PROPERTIES FIXTURES_SETUP StrataInputSequenceClean LABELS "feature")
	add_test(NAME StrataEditor.InputSequenceCopy COMMAND "${CMAKE_COMMAND}" -E copy_directory "${STRATA_FEATURE_TEST_DIR}" "${STRATA_INPUT_SEQUENCE_DIR}/Project")
	set_tests_properties(StrataEditor.InputSequenceCopy PROPERTIES FIXTURES_REQUIRED StrataInputSequenceClean FIXTURES_SETUP StrataInputSequenceProject
		LABELS "feature")

	add_test(NAME StrataEditor.InputSequence
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--no-gpu|--no-automation|--frames|600|--project|${STRATA_INPUT_SEQUENCE_DIR}/Project/FeatureTest.stproj|--commands|${CMAKE_CURRENT_BINARY_DIR}/InputSequenceCommands-$<CONFIG>.json"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.InputSequence PROPERTIES FIXTURES_REQUIRED StrataInputSequenceProject LABELS "feature")
	add_test(NAME StrataEditor.InputSequenceWindowed
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:StrataEditor>"
			"-DARGUMENTS=--windowed|--no-automation|--frames|600|--project|${STRATA_INPUT_SEQUENCE_DIR}/Project/FeatureTest.stproj|--commands|${CMAKE_CURRENT_BINARY_DIR}/InputSequenceCommands-$<CONFIG>.json"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/Editor/RunAndExpect.cmake")
	set_tests_properties(StrataEditor.InputSequenceWindowed PROPERTIES FIXTURES_REQUIRED StrataInputSequenceProject DEPENDS StrataEditor.InputSequence
		LABELS "gpu")
endif()
