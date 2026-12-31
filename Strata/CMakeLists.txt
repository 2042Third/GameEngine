# The Strata engine: one static library per layer of the layer table (StrataTests/Architecture/Layers.json), made by
# strata_add_layer_libraries (CMake/StrataLayers.cmake): the table is the build. Strata (INTERFACE) links every layer a
# game contains, StrataTooling (INTERFACE) the tooling layers (the asset pipeline, the network, ImGui).

# Code generation every engine object shares, whichever layer compiles it: the instruction sets of Strata's STRATA_USE_*
# options (/arch:AVX2 on MSVC x64 with the Visual Studio generators, nothing with cl under Ninja; -mavx2 -mbmi -mpopcnt
# -mlzcnt -mf16c -mfma -mfpmath=sse on x86 GCC and Clang; -pthread off Windows), from strata_engine_cpu_options
# (CMake/StrataCompilerOptions.cmake), so that builds without the physics module generate the same code. box3d is
# compiled with its own flags (Strata/vendor/CMakeLists.txt), not these.
strata_engine_cpu_options(STRATA_ENGINE_CPU_OPTIONS)
add_library(StrataEngineCodegen INTERFACE)
target_compile_options(StrataEngineCodegen INTERFACE ${STRATA_ENGINE_CPU_OPTIONS})

strata_add_layer_libraries(
	TABLE "${PROJECT_SOURCE_DIR}/StrataTests/Architecture/Layers.json"
	SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/src"
	LIBRARIES_FILE "${CMAKE_CURRENT_BINARY_DIR}/LayerLibraries.json")

# Every layer reaches the engine's headers and the generated ones through Core.
target_include_directories(Strata_Core PUBLIC
	"${CMAKE_CURRENT_SOURCE_DIR}/src"
	"${CMAKE_CURRENT_BINARY_DIR}/Generated")
# Which optional modules and backends the engine has (STRATA_WITH_*), 1 or 0, for every target that links the engine: definitions rather
# than a generated header, so that no file can read one as 0 for want of an include.
target_compile_definitions(Strata_Core PUBLIC
	"ST_WITH_PHYSICS=$<BOOL:${STRATA_WITH_PHYSICS}>"
	"ST_WITH_AUDIO=$<BOOL:${STRATA_WITH_AUDIO}>"
	"ST_WITH_ANIMATION=$<BOOL:${STRATA_WITH_ANIMATION}>"
	"ST_WITH_VFX=$<BOOL:${STRATA_WITH_VFX}>"
	"ST_WITH_NAVIGATION=$<BOOL:${STRATA_WITH_NAVIGATION}>"
	"ST_WITH_GLFW=$<BOOL:${STRATA_WITH_GLFW}>")

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/Strata/Core/Version.h.in" "${CMAKE_CURRENT_BINARY_DIR}/Generated/Strata/Core/Version.h" @ONLY)
# The commit the engine is built from (c_EngineCommit: editor.status, About), read from git at every build: the header is
# rewritten only when the commit changed, so only its includers recompile after a commit or a checkout.
find_package(Git QUIET)
set(STRATA_VERSION_COMMIT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/Generated/Strata/Core/VersionCommit.h")
add_custom_target(StrataVersionCommit
	COMMAND "${CMAKE_COMMAND}" "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DOUTPUT=${STRATA_VERSION_COMMIT_HEADER}"
		-P "${PROJECT_SOURCE_DIR}/CMake/StrataVersionCommit.cmake"
	BYPRODUCTS "${STRATA_VERSION_COMMIT_HEADER}"
	COMMENT "Reading the git commit of the build"
	VERBATIM)
add_dependencies(Strata_Core StrataVersionCommit)

# Vendor and system libraries, attached to the layers that use them. A layer that needs another adds a row here.
strata_layer_link(Core PUBLIC glm EnTT spdlog::spdlog nlohmann_json::nlohmann_json)
if(STRATA_ENABLE_TRACY)
	target_compile_definitions(Strata_Core PUBLIC ST_ENABLE_TRACY)
	strata_layer_link(Core PUBLIC Tracy::TracyClient)
endif()
if(WIN32)
	strata_layer_link(Core PRIVATE shell32 shlwapi ole32 bcrypt dbghelp)
	strata_layer_link(Network PRIVATE ws2_32)
elseif(APPLE)
	strata_layer_link(Core PRIVATE "-framework CoreFoundation")
	# The Dock icon (Platform/GLFW/GLFWApplicationIcon.cpp), through the Objective-C runtime: App, not Core, so that programs
	# without a window (StrataCLI) do not load AppKit; a build without the window backend has no Dock icon.
	if(STRATA_WITH_GLFW)
		strata_layer_link(App PRIVATE "-framework AppKit" objc)
	endif()
else()
	find_package(Threads REQUIRED)
	strata_layer_link(Core PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
strata_layer_link(App PRIVATE Vulkan::Headers stb)
if(STRATA_WITH_GLFW)
	strata_layer_link(App PRIVATE glfw)
endif()
strata_layer_link(Asset PRIVATE zstd_decompress)
strata_layer_link(Renderer PUBLIC nvrhi)
strata_layer_link(Renderer PRIVATE nvrhi_vk Vulkan::Headers stb MikkTSpace meshoptimizer)
strata_layer_link(Physics PRIVATE box3d)
strata_layer_link(Navigation PRIVATE recastnavigation)
strata_layer_link(Audio PRIVATE miniaudio)
# Only the C ABI header (StrataScript/ScriptABI.h); the engine never includes the script SDK.
strata_layer_link(Scripting PRIVATE StrataScriptCore)
strata_layer_link(ImGui PUBLIC imgui)
# Only the asset pack writer (tooling) references compression: games link none of it.
strata_layer_link(AssetPipeline PRIVATE stb cgltf meshoptimizer zstd_compress)

# Engine shaders, compiled to SPIR-V at build time and embedded in the renderer (ImGui's too: one registry per build).
strata_add_shaders(Strata_Renderer
	SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
	SHADERS
		ImGui.vert
		ImGui.frag
		Debug/ColorTriangle.vert
		Debug/ColorTriangle.frag
		Scene/Mesh.vert
		Scene/DepthPrepass.frag
		Scene/Forward.frag
		Scene/Wireframe.frag
		Scene/Skybox.frag
		Scene/ShadowMesh.vert
		Scene/ShadowMask.frag
		Scene/LightClusters.comp
		Scene/DecalClusters.comp
		Scene/LightCull.comp
		Scene/LightCompact.comp
		Scene/Cull.comp
		Scene/CullBuild.comp
		Scene/CullFeedback.comp
		Scene/CascadeFit.comp
		Scene/ShadowRanges.comp
		Scene/LocalShadowRanges.comp
		Scene/HZBBuild.comp
		Scene/MotionCopy.comp
		Debug/LODSelection.comp
		Debug/ShadowViewStats.comp
		Debug/BlueNoise.comp
		Debug/TraceRays.comp
		Debug/ShadeRays.comp
		RayTracing/BuildInstances.comp
		RayTracing/BuildLightGrid.comp
		RayTracing/PathTrace.comp
		RayTracing/ShowPathTrace.frag
		RayTracing/SkinVertices.comp
		IBL/EquirectToCube.comp
		IBL/ProceduralSky.comp
		IBL/CubeDownsample.comp
		IBL/Irradiance.comp
		IBL/Prefilter.comp
		IBL/ProbeIrradiance.comp
		IBL/RoomLight.comp
		IBL/BRDFLut.comp
		Effects/AODepthMips.comp
		Effects/GTAO.comp
		Effects/AODenoise.comp
		Effects/ReflectionNearestDepth.comp
		Effects/ReflectionDepth.comp
		Effects/ScreenSpaceReflectionsSpatial.comp
		Effects/ReflectionResolve.comp
		Effects/ReflectionRays.comp
		Effects/TracedReflections.comp
		Effects/ReflectionAir.comp
		Effects/ReflectionGather.comp
		Effects/ReflectionFill.comp
		Effects/ReflectionResolveTraced.comp
		Effects/ReflectionPicture.comp
		Effects/ReflectionSpread.comp
		Effects/SceneColorCopy.comp
		Effects/PlanarPicture.comp
		Effects/PlanarSurfaces.comp
		Effects/PlanarSurfacesMerge.comp
		Effects/ScreenShadows.frag
		Effects/ContactShadows.frag
		Effects/ScreenShadowsBlur.frag
		Effects/AreaScreenShadows.frag
		Effects/LocalScreenShadows.frag
		Effects/LightingViewStats.comp
		GI/VoxelTriangles.comp
		GI/VoxelTiles.comp
		GI/VoxelFill.comp
		GI/VoxelFinalize.comp
		GI/VoxelMovers.comp
		GI/VoxelView.frag
		GI/VoxelInject.comp
		GI/VoxelDownsample.comp

		GI/ProbeValidity.comp
		GI/ProbeOriginRays.comp
		GI/ProbeWeights.comp
		GI/CascadeMarch.comp
		GI/CascadeRays.comp
		GI/FieldReduce.comp
		GI/ProbeView.frag
		PostProcess/Fullscreen.vert
		PostProcess/Tonemap.frag
		PostProcess/MotionBlurTiles.comp
		PostProcess/MotionBlurNeighbors.comp
		PostProcess/MotionBlur.comp
		PostProcess/DepthOfFieldPrepare.comp
		PostProcess/DepthOfFieldTiles.comp
		PostProcess/DepthOfFieldDilate.comp
		PostProcess/DepthOfFieldGather.comp
		PostProcess/DepthOfFieldComposite.comp
		PostProcess/Histogram.comp
		PostProcess/Exposure.comp
		PostProcess/Bloom.comp
		PostProcess/LensFlare.comp
		PostProcess/TAA.comp
		PostProcess/FXAA.frag
		PostProcess/MorphologicalEdges.frag
		PostProcess/MorphologicalWeights.frag
		PostProcess/MorphologicalBlend.frag
		PostProcess/Copy.frag
		IBL/AtmosphereTransmittance.comp
		IBL/AtmosphereMultipleScattering.comp
		IBL/AtmosphereSkyView.comp
		IBL/AtmosphereAerial.comp
		IBL/AtmosphereCube.comp
		Overlay/Grid.frag
		Overlay/Outline.frag
		Overlay/StatusTint.frag
		Overlay/MotionView.frag
		Overlay/ShadowView.frag
		Overlay/LightingView.frag
		Overlay/DebugLine.vert
		Overlay/DebugLine.frag
		Overlay/CulledView.vert
		Overlay/Text.vert
		Overlay/Text.frag
		GameUI/UIQuad.vert
		GameUI/UIQuad.frag
		VFX/Clear.comp
		VFX/Update.comp
		VFX/Spawn.comp
		VFX/Events.comp
		VFX/Scan.comp
		VFX/Compact.comp
		VFX/Sort.comp
		VFX/ParticleLight.comp
		VFX/Particle.vert
		VFX/Particle.frag
	VARIANTS
		"Scene/Forward.frag|Scene/ForwardTransparent.frag|ST_FORWARD_TRANSPARENT"
		"Scene/Forward.frag|Scene/ForwardGlass.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDs.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS"
		"Scene/Forward.frag|Scene/ForwardGlassVelocity.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_VELOCITY"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsVelocity.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_VELOCITY"
		"Scene/Forward.frag|Scene/ForwardAreaLights.frag|ST_AREA_LIGHTS"
		"Scene/Forward.frag|Scene/ForwardTransparentAreaLights.frag|ST_FORWARD_TRANSPARENT,ST_AREA_LIGHTS"
		"Scene/Forward.frag|Scene/ForwardGlassAreaLights.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_AREA_LIGHTS"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsAreaLights.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_AREA_LIGHTS"
		"Scene/Forward.frag|Scene/ForwardGlassVelocityAreaLights.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_VELOCITY,ST_AREA_LIGHTS"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsVelocityAreaLights.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_VELOCITY,ST_AREA_LIGHTS"
		"Scene/Forward.frag|Scene/ForwardField.frag|ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardTransparentField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassVelocityField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_VELOCITY,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsVelocityField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_VELOCITY,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardAreaLightsField.frag|ST_AREA_LIGHTS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardTransparentAreaLightsField.frag|ST_FORWARD_TRANSPARENT,ST_AREA_LIGHTS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassAreaLightsField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_AREA_LIGHTS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsAreaLightsField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_AREA_LIGHTS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassVelocityAreaLightsField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_VELOCITY,ST_AREA_LIGHTS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsVelocityAreaLightsField.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_VELOCITY,ST_AREA_LIGHTS,ST_FORWARD_FIELD"
		"Scene/Forward.frag|Scene/ForwardFieldNear.frag|ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardTransparentFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassVelocityFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_VELOCITY,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsVelocityFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_VELOCITY,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardAreaLightsFieldNear.frag|ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardTransparentAreaLightsFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassAreaLightsFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsAreaLightsFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassVelocityAreaLightsFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_VELOCITY,ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardGlassNoEntityIDsVelocityAreaLightsFieldNear.frag|ST_FORWARD_TRANSPARENT,ST_FORWARD_GLASS,ST_NO_ENTITY_IDS,ST_VELOCITY,ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR"
		"Scene/Forward.frag|Scene/ForwardDecals.frag|ST_DECALS"
		"Scene/Forward.frag|Scene/ForwardAreaLightsDecals.frag|ST_AREA_LIGHTS,ST_DECALS"
		"Scene/Forward.frag|Scene/ForwardFieldDecals.frag|ST_FORWARD_FIELD,ST_DECALS"
		"Scene/Forward.frag|Scene/ForwardAreaLightsFieldDecals.frag|ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_DECALS"
		"Scene/Forward.frag|Scene/ForwardFieldNearDecals.frag|ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR,ST_DECALS"
		"Scene/Forward.frag|Scene/ForwardAreaLightsFieldNearDecals.frag|ST_AREA_LIGHTS,ST_FORWARD_FIELD,ST_FORWARD_FIELD_NEAR,ST_DECALS"
		"Debug/ShadeRays.comp|Debug/ShadeRaysField.comp|ST_RAY_HIT_FIELD"
		"Debug/ShadeRays.comp|Debug/ShadeRaysFieldNear.comp|ST_RAY_HIT_FIELD,ST_GI_FIELD_NEAR_PROBES"
		"Effects/PlanarSurfacesMerge.comp|Effects/PlanarSurfacesMergeTraced.comp|ST_TRACED_REFLECTIONS"
		"Effects/TracedReflections.comp|Effects/TracedReflectionsField.comp|ST_RAY_HIT_FIELD"
		"Effects/TracedReflections.comp|Effects/TracedReflectionsFieldNear.comp|ST_RAY_HIT_FIELD,ST_GI_FIELD_NEAR_PROBES"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassNoEntityIDs.frag|ST_NO_ENTITY_IDS"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassVelocity.frag|ST_VELOCITY"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassNoEntityIDsVelocity.frag|ST_NO_ENTITY_IDS,ST_VELOCITY"
		"Scene/DepthPrepass.frag|Scene/SelectionMask.frag|ST_SELECTION_MASK"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassSurface.frag|ST_VELOCITY,ST_PREPASS_SURFACE"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassNoEntityIDsSurface.frag|ST_NO_ENTITY_IDS,ST_VELOCITY,ST_PREPASS_SURFACE"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassSurfaceStill.frag|ST_PREPASS_SURFACE"
		"Effects/PlanarPicture.comp|Effects/PlanarPictureDownsample.comp|ST_DOWNSAMPLE"
		"Effects/ReflectionPicture.comp|Effects/ReflectionPictureDownsample.comp|ST_DOWNSAMPLE"
		"Effects/ReflectionFill.comp|Effects/ReflectionFillSpread.comp|ST_SPREAD"
		"Effects/PlanarSurfaces.comp|Effects/PlanarSurfacesMotion.comp|ST_PLANAR_MOTION"
		"PostProcess/TAA.comp|PostProcess/TAAPlanar.comp|ST_PLANAR_REFLECTIONS"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassNoEntityIDsSurfaceStill.frag|ST_NO_ENTITY_IDS,ST_PREPASS_SURFACE"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassSurfaceLightSurfaces.frag|ST_VELOCITY,ST_PREPASS_SURFACE,ST_PREPASS_LIGHT_SURFACES"
		"Scene/DepthPrepass.frag|Scene/DepthPrepassNoEntityIDsSurfaceLightSurfaces.frag|ST_NO_ENTITY_IDS,ST_VELOCITY,ST_PREPASS_SURFACE,ST_PREPASS_LIGHT_SURFACES"
		"Overlay/Outline.frag|Overlay/OutlineMask.frag|ST_OUTLINE_MASK"
		"Scene/Mesh.vert|Scene/MeshSkinned.vert|ST_SKINNED"
		"Scene/Mesh.vert|Scene/MeshVelocity.vert|ST_VELOCITY"
		"Scene/Mesh.vert|Scene/MeshSkinnedVelocity.vert|ST_SKINNED,ST_VELOCITY"
		"Scene/Mesh.vert|Scene/MeshClipped.vert|ST_CLIP_PLANE"
		"Scene/Mesh.vert|Scene/MeshSkinnedClipped.vert|ST_SKINNED,ST_CLIP_PLANE"
		"Scene/Mesh.vert|Scene/MeshVelocityClipped.vert|ST_VELOCITY,ST_CLIP_PLANE"
		"Scene/Mesh.vert|Scene/MeshSkinnedVelocityClipped.vert|ST_SKINNED,ST_VELOCITY,ST_CLIP_PLANE"
		"Scene/ShadowMesh.vert|Scene/ShadowMeshSkinned.vert|ST_SKINNED"
		"Scene/ShadowMesh.vert|Scene/LocalShadowMesh.vert|ST_LOCAL_SHADOW"
		"Scene/ShadowMesh.vert|Scene/LocalShadowMeshSkinned.vert|ST_SKINNED,ST_LOCAL_SHADOW"
		"Scene/Cull.comp|Scene/CullShadow.comp|ST_CULL_SHADOW"
		"Scene/Cull.comp|Scene/CullShadowAreaViews.comp|ST_CULL_SHADOW,ST_CULL_AREA_VIEWS"
		"Effects/ScreenSpaceReflectionsSpatial.comp|Effects/ScreenSpaceReflections.comp|ST_HALF_TRACE"
		"Effects/ScreenSpaceReflectionsSpatial.comp|Effects/ScreenSpaceReflectionsLightSurfaces.comp|ST_HALF_TRACE,ST_SSR_LIGHT_SURFACES"
		"Effects/ScreenSpaceReflectionsSpatial.comp|Effects/ScreenSpaceReflectionsSpatialLightSurfaces.comp|ST_SSR_LIGHT_SURFACES"
		"Effects/ScreenSpaceReflectionsSpatial.comp|Effects/ScreenSpaceReflectionsSpatialNoOffset.comp|ST_NO_OFFSET"
		"Effects/ScreenSpaceReflectionsSpatial.comp|Effects/ScreenSpaceReflectionsSpatialNoOffsetLightSurfaces.comp|ST_NO_OFFSET,ST_SSR_LIGHT_SURFACES"
		"Scene/HZBBuild.comp|Scene/HZBBuildArray.comp|ST_HZB_ARRAY"
		"Scene/ShadowRanges.comp|Scene/ShadowRangesDownsample.comp|ST_SHADOW_RANGES_DOWNSAMPLE"
		"Scene/LocalShadowRanges.comp|Scene/LocalShadowRangesDownsample.comp|ST_LOCAL_SHADOW_RANGES_DOWNSAMPLE"
		"Effects/ScreenShadowsBlur.frag|Effects/AreaShadowsBlur.frag|ST_AREA_SHADOW_BLUR"
		"Effects/LocalScreenShadows.frag|Effects/LocalScreenShadowsUpsample.frag|ST_LOCAL_SHADOW_MASK_UPSAMPLE"
		"Effects/GTAO.comp|Effects/GTAOHalf.comp|ST_AO_HALF"
		"Effects/GTAO.comp|Effects/GTAODepthMips.comp|ST_AO_DEPTH_MIPS"
		"Effects/GTAO.comp|Effects/GTAODepthMipsHalf.comp|ST_AO_DEPTH_MIPS,ST_AO_HALF"
		"Scene/Skybox.frag|Scene/SkyboxAtmosphere.frag|ST_ATMOSPHERE"
		"Effects/AODenoise.comp|Effects/AODenoiseHalf.comp|ST_AO_HALF"
		"Effects/AODenoise.comp|Effects/AODenoiseClipped.comp|ST_CLIP_PLANE"
		"Effects/AODenoise.comp|Effects/AODenoiseClippedHalf.comp|ST_CLIP_PLANE,ST_AO_HALF"
		"Effects/ReflectionResolve.comp|Effects/ReflectionResolveHalf.comp|ST_HALF_TRACE"
		"Effects/SceneColorCopy.comp|Effects/SceneColorCopyFallback.comp|ST_SCENE_COLOR_FALLBACK"
		"PostProcess/FXAA.frag|PostProcess/FXAAWideSubpixel.frag|ST_FXAA_WIDE_SUBPIXEL"
		"GI/ProbeValidity.comp|GI/ProbeValidityNear.comp|ST_GI_NEAR_PASS"
		"GI/ProbeWeights.comp|GI/ProbeWeightsNear.comp|ST_GI_NEAR_PASS"
		"GI/CascadeMarch.comp|GI/CascadeMarchNear.comp|ST_GI_NEAR_PASS"
		"GI/FieldReduce.comp|GI/FieldReduceNear.comp|ST_GI_NEAR_PASS"
		"GI/CascadeMarch.comp|GI/CascadeMarchCells.comp|ST_GI_CELL_MARCH"
		"GI/CascadeMarch.comp|GI/CascadeMarchNearCells.comp|ST_GI_NEAR_PASS,ST_GI_CELL_MARCH"
		"GI/FieldReduce.comp|GI/FieldReduceCells.comp|ST_GI_CELL_MARCH"
		"GI/FieldReduce.comp|GI/FieldReduceNearCells.comp|ST_GI_NEAR_PASS,ST_GI_CELL_MARCH"
		"GI/ProbeWeights.comp|GI/ProbeWeightsRays.comp|ST_GI_TRACED"
		"GI/ProbeWeights.comp|GI/ProbeWeightsNearRays.comp|ST_GI_NEAR_PASS,ST_GI_TRACED"
		"GI/CascadeRays.comp|GI/CascadeRaysNear.comp|ST_GI_NEAR_PASS"
		"GI/FieldReduce.comp|GI/FieldReduceRays.comp|ST_GI_TRACED"
		"GI/FieldReduce.comp|GI/FieldReduceNearRays.comp|ST_GI_NEAR_PASS,ST_GI_TRACED"
		"VFX/Events.comp|VFX/EventsCount.comp|ST_EVENTS_COUNT"
		"VFX/Events.comp|VFX/EventsAdvance.comp|ST_EVENTS_ADVANCE"
		"VFX/Scan.comp|VFX/ScanAdd.comp|ST_SCAN_ADD"
		"VFX/Particle.vert|VFX/ParticleClipped.vert|ST_CLIP_PLANE"
		"VFX/Compact.comp|VFX/CompactCount.comp|ST_COMPACT_COUNT"
		"VFX/Compact.comp|VFX/CompactScan.comp|ST_COMPACT_SCAN"
		"VFX/Sort.comp|VFX/SortSetup.comp|ST_SORT_SETUP"
		"VFX/Sort.comp|VFX/SortCount.comp|ST_SORT_COUNT"
		"VFX/Sort.comp|VFX/SortReduce.comp|ST_SORT_REDUCE"
		"VFX/Sort.comp|VFX/SortScan.comp|ST_SORT_SCAN"
		"VFX/Sort.comp|VFX/SortScanAdd.comp|ST_SORT_SCAN_ADD"
	# The depth prepass's EQUAL test needs the forward pass's positions bit-identical (Scene/Mesh.vert).
	INVARIANT_POSITION
		Scene/Mesh.vert
	# Global illumination's passes keep a history of their own results, which must be the same for the same frames in
	# every renderer and process (Docs/DeveloperGuide.md, "Global illumination", History): no operation of theirs may be
	# fused by the driver, which may fuse them one way in one compile of a pipeline and another way in the next.
	PRECISE_MATH
		GI/VoxelTriangles.comp
		GI/VoxelTiles.comp
		GI/VoxelFill.comp
		GI/VoxelFinalize.comp
		GI/VoxelMovers.comp
		GI/VoxelInject.comp
		GI/VoxelDownsample.comp
		GI/ProbeValidity.comp
		GI/ProbeValidityNear.comp
		GI/ProbeWeights.comp
		GI/ProbeWeightsNear.comp
		GI/CascadeMarch.comp
		GI/CascadeMarchNear.comp
		GI/FieldReduce.comp
		GI/FieldReduceNear.comp
		GI/CascadeMarchCells.comp
		GI/CascadeMarchNearCells.comp
		GI/FieldReduceCells.comp
		GI/FieldReduceNearCells.comp
		GI/ProbeWeightsRays.comp
		GI/ProbeWeightsNearRays.comp
		GI/CascadeRays.comp
		GI/CascadeRaysNear.comp
		GI/ProbeOriginRays.comp
		GI/FieldReduceRays.comp
		GI/FieldReduceNearRays.comp
		# Particles are simulated on the GPU once for every view and grouping of steps into frames, and tests hold them to
		# their CPU twin (VFX/ParticleMath.cpp): no fused operation may make one compile differ from another or the twin.
		VFX/Update.comp
		VFX/Spawn.comp
		VFX/Events.comp
		VFX/EventsCount.comp)

# The default font of text rendering (Roboto Medium, Apache License 2.0; see ThirdPartyNotices.md).
strata_embed_file(Strata_Renderer "${CMAKE_CURRENT_SOURCE_DIR}/vendor/imgui/misc/fonts/Roboto-Medium.ttf" GetDefaultFont)

# What programs link: Strata, every layer a game contains, and StrataTooling, the layers only tools contain.
add_library(Strata INTERFACE)
foreach(layer IN LISTS STRATA_RUNTIME_LAYERS)
	target_link_libraries(Strata INTERFACE Strata_${layer})
endforeach()
add_library(StrataTooling INTERFACE)
foreach(layer IN LISTS STRATA_TOOLING_LAYERS)
	target_link_libraries(StrataTooling INTERFACE Strata_${layer})
endforeach()
set(STRATA_RUNTIME_LAYERS "${STRATA_RUNTIME_LAYERS}" PARENT_SCOPE)
set(STRATA_TOOLING_LAYERS "${STRATA_TOOLING_LAYERS}" PARENT_SCOPE)
