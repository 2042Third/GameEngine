# What the tests compute on the CPU for millions of rays or texels: the path tracers the renderer's light is judged against, and
# the reading of pictures. Compiled optimized in every configuration: without it these took most of the GPU label's time in Debug,
# where the frames they judge took little.
# In a directory of their own, because the flags of a configuration belong to a directory.
if(MSVC)
	# The runtime checks (/RTC1) refuse the optimizer.
	string(REGEX REPLACE "/RTC(1|c|s|u|su)" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
	string(REGEX REPLACE "/Od|/Ob0" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
	string(APPEND CMAKE_CXX_FLAGS_DEBUG " /O2 /Ob2")
else()
	string(APPEND CMAKE_CXX_FLAGS_DEBUG " -O2")
endif()

add_library(StrataTestsReference STATIC CornellReference.cpp CornellReference.h Pictures.cpp Pictures.h TriangleTracerRays.cpp "${PROJECT_SOURCE_DIR}/StrataTests/src/Renderer/TriangleTracer.h")
strata_configure_target(StrataTestsReference)
target_include_directories(StrataTestsReference PUBLIC "${PROJECT_SOURCE_DIR}/StrataTests" PRIVATE "${PROJECT_SOURCE_DIR}/StrataTests/src")
target_link_libraries(StrataTestsReference PUBLIC glm)
