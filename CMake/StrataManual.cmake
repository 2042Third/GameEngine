# The Manual people read: Docs/Manual's pages (and the skills they link to) turned into HTML with a list of the guides and a
# search, by StrataManualTool, built for the host from CMake/StrataManualTool: standard library only, none of the engine.
#
#   strata_add_manual(<target>)
#
# adds the target StrataManual, which <target> depends on. Every build of it writes, only where something changed,
#   <the folder of <target>'s program>/Manual/   index.html and a page per guide: what Help > Manual opens
#                                                (EditorContext::GetDefaultManualDirectory)
#   STRATA_MANUAL_PACKAGE_DIR/Docs/Manual/       the guides' Markdown with links that work in a release, where the skills lie
#                                                in Skills/ and the documentation of the engine stays on the web
# (CMake/StrataPackaging.cmake installs both), and fails with every link that leads nowhere.

set(_strataManualToolDir "${CMAKE_CURRENT_LIST_DIR}/StrataManualTool")
add_library(StrataManualToolCore STATIC
	"${_strataManualToolDir}/ManualBuild.cpp" "${_strataManualToolDir}/ManualBuild.h"
	"${_strataManualToolDir}/ManualFiles.h"
	"${_strataManualToolDir}/ManualPages.cpp" "${_strataManualToolDir}/ManualPages.h")
target_include_directories(StrataManualToolCore PUBLIC "${_strataManualToolDir}")
strata_configure_target(StrataManualToolCore)
add_executable(StrataManualTool "${_strataManualToolDir}/StrataManualTool.cpp")
target_link_libraries(StrataManualTool PRIVATE StrataManualToolCore)
if(WIN32)
	# Folders of any name: the program's arguments are UTF-8 with it.
	target_sources(StrataManualTool PRIVATE "${PROJECT_SOURCE_DIR}/CMake/Strata.manifest")
endif()
strata_configure_target(StrataManualTool)
# Not among the programs in bin/<Config>: it runs only in the build and its tests.
set_target_properties(StrataManualTool PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools")
unset(_strataManualToolDir)

# Per configuration: the Manual of two configurations built side by side must not share files.
set(STRATA_MANUAL_PACKAGE_DIR "${PROJECT_BINARY_DIR}/ManualPackage/$<CONFIG>")

function(strata_add_manual target)
	# Documents that do not ship are read on the web, at the release's own tag: main's headings move on.
	add_custom_target(StrataManual
		COMMAND StrataManualTool build
			--repository "${PROJECT_SOURCE_DIR}"
			--pages "$<TARGET_FILE_DIR:${target}>/Manual"
			--package "${STRATA_MANUAL_PACKAGE_DIR}"
			--version "${PROJECT_VERSION}"
			--repository-url "${PROJECT_HOMEPAGE_URL}/blob/v${PROJECT_VERSION}/"
		COMMENT "Making the Manual's pages"
		VERBATIM)
	add_dependencies(${target} StrataManual)
endfunction()
