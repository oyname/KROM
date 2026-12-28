cmake_minimum_required(VERSION 3.22)
project(KROMEngine VERSION 0.9.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
if(NOT WIN32)
    # The editor's script modules (krom_scripts_<project>.so) link the engine's
    # static libraries; a shared object needs them position independent.
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

if(MSVC)
    add_compile_options(/W4 /permissive- /Zc:__cplusplus /utf-8 /MP /wd4100 /wd4201)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_compile_options(-g -O0 -fsanitize=address,undefined)
        add_link_options(-fsanitize=address,undefined)
    else()
        add_compile_options(-O2 -DNDEBUG)
    endif()
endif()

# Independently selectable for A/B capture. Keep release defaults unchanged.
option(KROM_EXPERIMENT_SSR_BUFFER "Read packed Vulkan reflection hits in the first filter" OFF)
option(KROM_EXPERIMENT_MIRROR_MOTION "Reproject planar mirror hits separately" OFF)
option(KROM_EXPERIMENT_POSE_REFIT "Refit only animated BVH instances with changed poses" OFF)
option(KROM_EXPERIMENT_RAY_OFFSET "Use precision-aware secondary ray origins" OFF)
option(KROM_EXPERIMENT_REFLECTION_MARKERS "Mark uncached reflection lighting in magenta for diagnostics" OFF)
option(KROM_EXPERIMENT_REFLECTION_SHADOW "Test visibility for uncached reflection lighting" OFF)
foreach(experiment IN ITEMS SSR_BUFFER MIRROR_MOTION POSE_REFIT RAY_OFFSET REFLECTION_SHADOW REFLECTION_MARKERS)
    if(KROM_EXPERIMENT_${experiment})
        add_compile_definitions(KROM_EXPERIMENT_${experiment}=1)
    endif()
endforeach()

option(KROM_USE_GLFW "Build GLFW platform layer when GLFW is available" ON)
option(KROM_PREFER_GLFW_PLATFORM "Use GLFW for Vulkan executables even when native Win32 is available" OFF)
option(KROM_BUILD_DX11 "Build DX11 backend" ${WIN32})
option(KROM_BUILD_VULKAN "Build Vulkan backend" ON)
option(KROM_BUILD_WEBGPU "Build WebGPU using Dawn or Emdawnwebgpu" OFF)
if(KROM_BUILD_WEBGPU)
    include(cmake/KromWebGPU.cmake)
endif()
option(KROM_MINIMAL "Only build core and the Null contract test" OFF)
option(KROM_BUILD_EDITOR "Build in-app ImGui editor" ON)
option(KROM_WITH_PHYSICS "Build physics addon (fetches Jolt Physics)" ON)
option(KROM_WITH_AUDIO "Build audio addon (fetches miniaudio)" ON)
option(KROM_WITH_PARTICLES "Build particle rendering (engine_particles); simulation is always built" ON)
if(KROM_BUILD_EDITOR AND NOT KROM_MINIMAL AND NOT KROM_WITH_PARTICLES)
    message(FATAL_ERROR "The editor draws particles: KROM_BUILD_EDITOR needs KROM_WITH_PARTICLES=ON")
endif()
option(KROM_WITH_2D "Build the 2D addon (sprites, 2D camera) and the Krom:: 2D commands (krom2d.h)" ON)
option(KROM_WITH_UI "Build drawing of game UI layouts (engine_ui); layouts themselves are always built" ON)
if(KROM_BUILD_EDITOR AND NOT KROM_MINIMAL AND NOT KROM_WITH_UI)
    message(FATAL_ERROR "The editor draws game UI: KROM_BUILD_EDITOR needs KROM_WITH_UI=ON")
endif()
include(CMakeDependentOption)
option(KROM_WITH_SHADOWS "Shadow maps and shadow masks" ON)
option(KROM_WITH_SCENE_BVH "GPU scene BVH and ray queries" ON)
option(KROM_WITH_GTAO "Ground-truth ambient occlusion" ON)
option(KROM_WITH_HIZ "Hi-Z passes and occlusion culling" ON)
option(KROM_WITH_SSR "Screen-space reflections" ON)
option(KROM_WITH_CONTACT_SHADOWS "Contact shadows" ON)
option(KROM_WITH_PROBES "Reflection probe rendering and baking" ON)
cmake_dependent_option(KROM_WITH_SURFACE_CACHE "Dynamic GI" ON "KROM_WITH_SCENE_BVH" OFF)
cmake_dependent_option(KROM_WITH_DDGI "Experimental world-space irradiance probes" OFF "KROM_WITH_SURFACE_CACHE" OFF)
cmake_dependent_option(KROM_WITH_RADIANCE_CASCADES "Radiance cascades" ON "KROM_WITH_SURFACE_CACHE" OFF)
cmake_dependent_option(KROM_WITH_MESHLET_CULLING "GPU meshlet culling" ON "KROM_WITH_HIZ" OFF)
if(KROM_BUILD_EDITOR AND NOT KROM_MINIMAL)
    # The editor's baking, diagnostics and debug views use these concrete APIs.
    foreach(_feature IN ITEMS SHADOWS PROBES SURFACE_CACHE RADIANCE_CASCADES HIZ CONTACT_SHADOWS)
        if(NOT KROM_WITH_${_feature})
            message(FATAL_ERROR "The full editor requires KROM_WITH_${_feature}. For a reduced runtime set KROM_BUILD_EDITOR=OFF.")
        endif()
    endforeach()
endif()
option(KROM_SHOW_CONSOLE "Show a console window alongside the engine window (logs always go to logs/<exe>.log)" OFF)

function(krom_apply_console_option target)
    if(WIN32 AND NOT KROM_SHOW_CONSOLE)
        set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE TRUE)
        set_target_properties(${target} PROPERTIES LINK_FLAGS "/ENTRY:mainCRTStartup")
    endif()
endfunction()

if(KROM_MINIMAL AND KROM_BUILD_SDK)
    message(FATAL_ERROR "KROM_MINIMAL is a Null test profile and cannot package a runtime SDK")
endif()
include(cmake/KromSdkBuild.cmake)

find_package(Threads REQUIRED)

add_library(engine_base INTERFACE)
target_include_directories(engine_base
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(engine_base INTERFACE Threads::Threads)

add_library(engine_renderer_api INTERFACE)
target_include_directories(engine_renderer_api
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(engine_renderer_api INTERFACE engine_base)

add_library(engine_rendergraph_layer STATIC
    src/rendergraph/RenderGraph.cpp
    src/rendergraph/ResourceAliaser.cpp)
target_include_directories(engine_rendergraph_layer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(engine_rendergraph_layer PUBLIC engine_renderer_api)

add_library(engine_material_layer STATIC
    src/renderer/ShaderParameterLayout.cpp
    src/renderer/ParameterBlob.cpp
    src/renderer/MaterialSystem.cpp
    src/renderer/MaterialGraphCutout.cpp
    src/renderer/MaterialGraphOpacity.cpp
    src/renderer/MaterialFeatureEval.cpp
    src/renderer/MaterialCBLayout.cpp
    src/renderer/VertexLayoutContract.cpp)
target_include_directories(engine_material_layer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(engine_material_layer PUBLIC engine_renderer_api)

add_library(engine_shader_layer STATIC
    src/renderer/ShaderCompiler.cpp
    src/renderer/ShaderCompilerShared.cpp
    src/renderer/ShaderCompilerD3D.cpp
    src/renderer/ShaderCompilerDXC.cpp
    src/renderer/ShaderCompilerSPIRV.cpp
    src/renderer/ShaderCompilerGLSL.cpp
    src/renderer/ShaderToolPaths.cpp
    src/renderer/ShaderConstantBufferReflection.cpp
    src/renderer/ShaderRuntime.cpp
    src/renderer/ShaderRuntimeResources.cpp
    src/renderer/ShaderRuntimeAssets.cpp
    src/renderer/ShaderRuntimeMaterials.cpp)
target_include_directories(engine_shader_layer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/src/renderer
)
target_link_libraries(engine_shader_layer PUBLIC engine_renderer_api engine_material_layer)

# meshoptimizer (third_party/meshoptimizer, MIT) - vendored, ohne Warnungen.
# Name mit engine_-Präfix, damit das SDK-Install (KromSdkInstall.cmake) die
# statische Abhängigkeit von engine_asset_pipeline mit exportiert.
file(GLOB KROM_MESHOPTIMIZER_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/meshoptimizer/*.cpp)
add_library(engine_meshoptimizer STATIC ${KROM_MESHOPTIMIZER_SOURCES})
if(MSVC)
    # /W4 kommt per add_compile_options; entfernen statt überschreiben (sonst D9025).
    get_target_property(_krom_meshopt_options engine_meshoptimizer COMPILE_OPTIONS)
    list(REMOVE_ITEM _krom_meshopt_options /W4)
    set_target_properties(engine_meshoptimizer PROPERTIES COMPILE_OPTIONS "${_krom_meshopt_options}")
    target_compile_options(engine_meshoptimizer PRIVATE /W0)
else()
    target_compile_options(engine_meshoptimizer PRIVATE -w)
endif()

add_library(engine_asset_pipeline STATIC
    src/assets/AssetPipeline.cpp
    src/assets/BuiltinMeshes.cpp
    src/assets/KMeshSerializer.cpp
    src/assets/ImageDecoder.cpp
    src/assets/TextureImporter.cpp
    src/assets/MeshTangents.cpp
    src/assets/MeshletBuilder.cpp)
target_include_directories(engine_asset_pipeline
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)
target_link_libraries(engine_asset_pipeline PUBLIC engine_base engine_renderer_api engine_material_layer engine_shader_layer)
target_link_libraries(engine_asset_pipeline PRIVATE engine_meshoptimizer)
if(EMSCRIPTEN)
    target_sources(engine_asset_pipeline PRIVATE third_party/bc/bc7decomp.cpp)
endif()

add_library(engine_renderer_runtime_layer STATIC
    src/renderer/RenderExtractionContext.cpp
    src/renderer/RenderPassRegistry.cpp
    src/renderer/RenderSceneSnapshot.cpp
    src/renderer/RenderWorld.cpp
    src/renderer/GpuPassProfiler.cpp
    src/renderer/GpuResourceRuntime.cpp
    src/renderer/PipelineCache.cpp)
target_include_directories(engine_renderer_runtime_layer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(engine_renderer_runtime_layer PUBLIC
    engine_renderer_api
    engine_rendergraph_layer
    engine_material_layer
    engine_asset_pipeline
)

add_library(engine_renderer_backend_layer STATIC
    src/renderer/DeviceFactory.cpp)
target_include_directories(engine_renderer_backend_layer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(engine_renderer_backend_layer PUBLIC engine_renderer_api)

add_library(engine_environment_layer STATIC
    src/renderer/EnvironmentSystem.cpp
    src/renderer/IBLBaker.cpp
    src/renderer/IBLCacheSerializer.cpp
    src/renderer/IBLResourceLoader.cpp)
target_include_directories(engine_environment_layer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/renderer
)
target_link_libraries(engine_environment_layer PUBLIC engine_renderer_api engine_asset_pipeline engine_shader_layer engine_renderer_runtime_layer)

add_library(engine_core STATIC
    # Core
    src/core/Logger.cpp
    src/core/LogFile.cpp
    src/core/ComponentTypeRegistry.cpp
    src/core/InternedString.cpp
    src/core/ModuleSystem.cpp
    # ECS
    src/ecs/Archetype.cpp
    src/ecs/World.cpp
    # Scene
    src/scene/Scene.cpp
    src/scene/TransformSystem.cpp
    src/scene/BoundsSystem.cpp
    # Jobs
    src/jobs/JobSystem.cpp
    # Serialization
    src/serialization/SceneSerializer.cpp
    # Collision
    src/collision/SceneQueries.cpp
    src/collision/MeshBvh.cpp
    src/collision/SceneBvh.cpp
    src/collision/WideBvh.cpp
    src/collision/SkinnedBvh.cpp
    # Platform
    src/platform/Window.cpp
    src/platform/DynamicModule.cpp
    src/platform/StdFilesystem.cpp
    src/platform/AssetPackages.cpp
    # Nativer Datei-Dialog: Win32-Impl auf Windows, Stub (gibt "" zurueck) auf Linux/macOS.
    # Fuer Linux: NativeFileDialog_Stub.cpp durch eine GTK- oder zenity-Implementierung ersetzen.
    # Fuer macOS: NativeFileDialog_Stub.cpp durch eine NSOpenPanel-Implementierung (.mm) ersetzen.
    $<IF:$<BOOL:${WIN32}>,src/platform/NativeFileDialog_Win32.cpp,src/platform/NativeFileDialog_Stub.cpp>)

if(WIN32)
    enable_language(C)
    target_sources(engine_core PRIVATE third_party/zstd/zstddeclib.c)
    if(MSVC)
        set_source_files_properties(third_party/zstd/zstddeclib.c PROPERTIES COMPILE_OPTIONS "/W0")
    endif()
endif()

target_include_directories(engine_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/src/renderer  # internal headers (FloatConvert.hpp, …)
)

target_link_libraries(engine_core PUBLIC Threads::Threads)

if(KROM_BUILD_EDITOR AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    add_executable(krom_texture_encoder tools/texture_encoder.cpp
        third_party/bc/bc7enc.cpp third_party/bc/rgbcx.cpp)
    target_include_directories(krom_texture_encoder PRIVATE third_party/bc)
    target_compile_definitions(krom_texture_encoder PRIVATE RGBCX_USE_SMALLER_TABLES=1 NOMINMAX)
    target_link_libraries(krom_texture_encoder PRIVATE engine_asset_pipeline)
endif()
if(KROM_BUILD_SDK)
    target_compile_definitions(engine_core PUBLIC KROM_SDK_BUILD_ID="${KROM_SDK_BUILD_ID}")
endif()
target_link_libraries(engine_core PRIVATE ${CMAKE_DL_LIBS})
# Static libraries that call each other: MSVC resolves this by itself, GNU ld needs
# the dependency declared so the archives are repeated on the link line.
# AssetPipeline uses Scene and StdFilesystem (engine_core), the shader runtime uses PipelineCache.
target_link_libraries(engine_asset_pipeline PRIVATE engine_core)
target_link_libraries(engine_shader_layer PRIVATE engine_renderer_runtime_layer)
if(WIN32)
    # Ole32: benoetigt fuer CoInitializeEx / CoCreateInstance (IFileOpenDialog)
    target_link_libraries(engine_core PRIVATE Ole32)
endif()

add_library(engine_renderer_orchestration_layer STATIC
    src/renderer/ECSExtractor.cpp
    src/renderer/FeatureRegistry.cpp
    src/renderer/FrameExtractionStage.cpp
    src/renderer/FrameConstantStage.cpp
    src/renderer/FrameShaderStage.cpp
    src/renderer/FrameUploadStage.cpp
    src/renderer/FrameGraphStage.cpp
    src/renderer/FrameExecutionStage.cpp
    src/renderer/RenderFrameOrchestrator.cpp
    src/renderer/RenderSystem.cpp
    src/renderer/PlatformRenderLoop.cpp)
target_include_directories(engine_renderer_orchestration_layer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/src/renderer
)
target_link_libraries(engine_renderer_orchestration_layer PUBLIC
    engine_core
    engine_rendergraph_layer
    engine_material_layer
    engine_shader_layer
    engine_asset_pipeline
    engine_renderer_backend_layer
    engine_environment_layer
    engine_renderer_runtime_layer
)

set(KROM_HAS_SHADERC 0)
set(KROM_SHADERC_TARGET "")

find_package(shaderc CONFIG QUIET)
if(NOT shaderc_FOUND)
    find_package(unofficial-shaderc CONFIG QUIET)
endif()

foreach(_krom_shaderc_target
        shaderc::shaderc
        shaderc_combined
        shaderc_shared
        shaderc)
    if(TARGET ${_krom_shaderc_target})
        set(KROM_SHADERC_TARGET ${_krom_shaderc_target})
        break()
    endif()
endforeach()

if(KROM_SHADERC_TARGET)
    target_link_libraries(engine_shader_layer PRIVATE ${KROM_SHADERC_TARGET})
    set(KROM_HAS_SHADERC 1)
    message(STATUS "  shaderc: ENABLED via CMake target '${KROM_SHADERC_TARGET}'")
else()
    set(_krom_shaderc_hints)
    if(DEFINED ENV{VULKAN_SDK} AND NOT "$ENV{VULKAN_SDK}" STREQUAL "")
        list(APPEND _krom_shaderc_hints
            "$ENV{VULKAN_SDK}"
            "$ENV{VULKAN_SDK}/Include"
            "$ENV{VULKAN_SDK}/Lib")
    endif()

    find_path(SHADERC_INCLUDE_DIR
        NAMES shaderc/shaderc.hpp
        HINTS ${_krom_shaderc_hints}
        PATH_SUFFIXES Include include)

    find_library(SHADERC_LIBRARY
        NAMES shaderc_combined shaderc_shared shaderc
        HINTS ${_krom_shaderc_hints}
        PATH_SUFFIXES Lib lib)

    if(SHADERC_INCLUDE_DIR AND SHADERC_LIBRARY)
        message(STATUS "  shaderc: headers/library found, but manual library linking is disabled to avoid MSVC Debug/Release STL mismatches; using tool fallback instead")
    else()
        message(STATUS "  shaderc: disabled (shaderc headers/library not found)")
    endif()
endif()

target_compile_definitions(engine_shader_layer PUBLIC KROM_HAS_SHADERC=${KROM_HAS_SHADERC})

if(KROM_USE_GLFW)
    find_path(GLFW_INCLUDE_DIR GLFW/glfw3.h)
    find_library(GLFW_LIBRARY NAMES glfw glfw3)
    if(GLFW_INCLUDE_DIR AND GLFW_LIBRARY)
        add_library(engine_platform_glfw STATIC
            src/platform/glfw/GLFWPlatform.cpp
            src/platform/glfw/GLFWWindow.cpp
            src/platform/glfw/GLFWInput.cpp
            src/platform/glfw/GLFWThread.cpp
        )
        target_include_directories(engine_platform_glfw
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:include>
                ${GLFW_INCLUDE_DIR}
        )
        target_link_libraries(engine_platform_glfw PUBLIC engine_core Threads::Threads ${GLFW_LIBRARY})
        if(UNIX AND NOT APPLE)
            find_package(X11 QUIET)
            if(X11_FOUND)
                target_link_libraries(engine_platform_glfw PRIVATE X11::X11)
            endif()
        endif()
        target_compile_definitions(engine_platform_glfw PUBLIC KROM_HAS_GLFW=1)
        set_property(TARGET engine_core APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS KROM_HAS_GLFW=1)
        message(STATUS "  GLFW platform: ENABLED")
    else()
        message(STATUS "  GLFW platform: disabled (GLFW headers/library not found)")
    endif()
endif()

if(WIN32)
    add_library(engine_platform_win32 STATIC
        src/platform/win32/Win32Platform.cpp
        src/platform/win32/Win32Window.cpp
        src/platform/win32/Win32Input.cpp
        src/platform/win32/Win32Thread.cpp)
    target_include_directories(engine_platform_win32
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        PRIVATE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win32>
    )
    target_link_libraries(engine_platform_win32 PUBLIC engine_core)
    # DwmExtendFrameIntoClientArea: drop shadow of frameless windows.
    target_link_libraries(engine_platform_win32 PRIVATE dwmapi)
    message(STATUS "  Win32 platform: ENABLED")
else()
    message(STATUS "  Win32 platform: disabled (not Windows)")
endif()

# The minimal profile compiles and tests the renderer contract without importing
# the editor, a production pipeline, a graphics SDK or gameplay dependencies.
add_subdirectory(addons/null)
# The minimal renderer test must link without a production pipeline or editor.
add_executable(krom_addon_tests tests/test_addon_contracts.cpp)
target_link_libraries(krom_addon_tests PRIVATE engine_renderer_orchestration_layer engine_null)
enable_testing()
add_test(NAME addon_contracts COMMAND krom_addon_tests)
add_test(NAME addon_boundaries COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckAddonBoundaries.cmake")

if(KROM_MINIMAL)
    include(cmake/KromAddonChecks.cmake)
    return()
endif()

# ── Jolt Physics (nur fuer addons/physics) ────────────────────
# Wird ausschliesslich PRIVATE von engine_physics gelinkt; kein anderer Teil
# der Engine sieht Jolt-Header.
if(KROM_WITH_PHYSICS)
    include(FetchContent)
    set(TARGET_UNIT_TESTS              OFF CACHE BOOL "" FORCE)
    set(TARGET_HELLO_WORLD             OFF CACHE BOOL "" FORCE)
    set(TARGET_PERFORMANCE_TEST        OFF CACHE BOOL "" FORCE)
    set(TARGET_SAMPLES                 OFF CACHE BOOL "" FORCE)
    set(TARGET_VIEWER                  OFF CACHE BOOL "" FORCE)
    set(ENABLE_INSTALL                 OFF CACHE BOOL "" FORCE)
    set(DOUBLE_PRECISION               OFF CACHE BOOL "" FORCE)
    set(ENABLE_ALL_WARNINGS            OFF CACHE BOOL "" FORCE)
    set(INTERPROCEDURAL_OPTIMIZATION   OFF CACHE BOOL "" FORCE)
    # Engine nutzt die dynamische MSVC-Runtime (/MD) und RTTI/Exceptions.
    set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
    set(OVERRIDE_CXX_FLAGS             OFF CACHE BOOL "" FORCE)
    set(CPP_RTTI_ENABLED               ON  CACHE BOOL "" FORCE)
    set(CPP_EXCEPTIONS_ENABLED         ON  CACHE BOOL "" FORCE)
    FetchContent_Declare(JoltPhysics
        GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
        GIT_TAG        v5.5.0
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  Build)
    FetchContent_MakeAvailable(JoltPhysics)
    message(STATUS "  Physics (Jolt v5.5.0): ENABLED")
else()
    message(STATUS "  Physics: disabled")
endif()

# ── miniaudio (nur fuer addons/audio) ────────────────────────
# Single-Header-Bibliothek; nur die Quellen werden geholt, kein eigenes CMake.
if(KROM_WITH_AUDIO)
    include(FetchContent)
    set(KROM_MINIAUDIO_VERSION 0.11.26)
    FetchContent_Declare(miniaudio
        GIT_REPOSITORY https://github.com/mackron/miniaudio.git
        GIT_TAG        ${KROM_MINIAUDIO_VERSION}
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  _krom_no_cmake)
    FetchContent_MakeAvailable(miniaudio)
    set(KROM_MINIAUDIO_DIR "${miniaudio_SOURCE_DIR}")
    message(STATUS "  Audio (miniaudio ${KROM_MINIAUDIO_VERSION}): ENABLED")
else()
    message(STATUS "  Audio: disabled")
endif()

# ── AddOns ────────────────────────────────────────────────────
add_subdirectory(addons/camera)
add_subdirectory(addons/lighting)
add_subdirectory(addons/mesh_renderer)
add_subdirectory(addons/particles)
if(KROM_WITH_2D)
    add_subdirectory(addons/sprite2d)
endif()
add_subdirectory(addons/dx11)
add_subdirectory(addons/vulkan)
add_subdirectory(addons/forward)
add_subdirectory(addons/debug_draw)
add_subdirectory(addons/text)
add_subdirectory(addons/ui)
add_subdirectory(addons/pbr)
add_subdirectory(addons/unlit)
add_subdirectory(addons/lit)
# Render features used by the stock hosts. Keep data readers (probe scene
# fields) and the Hi-Z math shared by Forward/SSR available independently.
add_library(engine_render_features INTERFACE)
function(krom_render_addon name switch)
    if(KROM_WITH_${switch} OR name STREQUAL "probes" OR name STREQUAL "hiz")
        add_subdirectory(addons/${name})
    endif()
    if(TARGET engine_${name})
        target_link_libraries(engine_render_features INTERFACE engine_${name})
        message(STATUS "  Render add-on ${name}: enabled")
    else()
        target_compile_definitions(engine_render_features INTERFACE KROM_NO_${switch}=1)
        message(STATUS "  Render add-on ${name}: disabled")
    endif()
endfunction()
krom_render_addon(scene_bvh SCENE_BVH)
krom_render_addon(shadow SHADOWS)
krom_render_addon(gtao GTAO)
krom_render_addon(hiz HIZ)
krom_render_addon(contact_shadow CONTACT_SHADOWS)
krom_render_addon(surface_cache SURFACE_CACHE)
krom_render_addon(radiance_cascades RADIANCE_CASCADES)
krom_render_addon(ddgi DDGI)
krom_render_addon(ssr SSR)
krom_render_addon(probes PROBES)
target_link_libraries(engine_render_features INTERFACE engine_probes_data)
add_subdirectory(addons/postprocess)
add_subdirectory(addons/outline)
add_subdirectory(addons/animation)
add_subdirectory(addons/script)
add_subdirectory(addons/prefab)
add_subdirectory(addons/gltf)
add_subdirectory(addons/physics)
add_subdirectory(addons/audio)
add_subdirectory(addons/gameplay)
if(KROM_BUILD_EDITOR)
    add_subdirectory(addons/editor)
    if(KROM_WITH_2D)
        add_subdirectory(addons/editor2d)
    endif()
    add_subdirectory(addons/mcp)
    add_subdirectory(addons/ai_agent)
endif()

include(cmake/KromAddonChecks.cmake)

# The 2D commands of the wrapper (krom2d.h) live in their own files.
function(krom_wrapper_add_2d target)
    if(NOT KROM_WITH_2D)
        return()
    endif()
    target_sources(${target} PRIVATE
        src/app/Krom2DSetup.cpp
        src/app/Krom2DSprites.cpp
        src/app/Krom2DAnimation.cpp
        src/app/Krom2DCollision.cpp
        src/app/Krom2DCamera.cpp
        src/app/Krom2DScreen.cpp
        src/app/Krom2DPhysics.cpp
        src/app/Krom2DTiles.cpp
        src/app/Krom2DLight.cpp)
    target_link_libraries(${target} PUBLIC engine_sprite2d)
    target_compile_definitions(${target} PUBLIC KROM_WITH_2D=1)
endfunction()

if(TARGET engine_platform_win32)
    add_library(engine_krom_wrapper_win32 STATIC
        src/app/KromWrapper.cpp
        src/app/KromAssetApi.cpp
        src/app/KromRenderApi.cpp
        src/app/KromPrefabSpawn.cpp
        src/app/KromProjectState.cpp
        src/app/KromEngineSetup.cpp
        src/app/KromEntityApi.cpp
        src/app/KromRenderSettings.cpp
        src/app/KromRuntimeMaterials.cpp
        src/app/KromSceneManager.cpp
        src/app/KromSurfaces.cpp)
    target_include_directories(engine_krom_wrapper_win32
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    target_compile_definitions(engine_krom_wrapper_win32 PUBLIC KROM_APP_USE_WIN32_PLATFORM=1)
    target_link_libraries(engine_krom_wrapper_win32
        PUBLIC
            engine_renderer_orchestration_layer
            engine_camera
            engine_forward
            engine_lighting
            engine_lit
            engine_unlit
            engine_pbr
            engine_mesh_renderer
            engine_render_features
            engine_animation
            engine_prefab
    )
    target_link_libraries(engine_krom_wrapper_win32 PUBLIC engine_platform_win32 engine_script engine_text engine_physics_data engine_audio_data engine_particles_data engine_ui_data)
    if(TARGET engine_gltf)
        target_link_libraries(engine_krom_wrapper_win32 PUBLIC engine_gltf)
        target_compile_definitions(engine_krom_wrapper_win32 PUBLIC KROM_WRAPPER_HAS_GLTF=1)
    endif()
    target_link_libraries(engine_krom_wrapper_win32 PUBLIC engine_gameplay)
    if(TARGET engine_physics)
        target_link_libraries(engine_krom_wrapper_win32 PUBLIC engine_physics)
        target_compile_definitions(engine_krom_wrapper_win32 PRIVATE KROM_WRAPPER_HAS_PHYSICS=1)
    endif()
    if(TARGET engine_audio)
        target_link_libraries(engine_krom_wrapper_win32 PUBLIC engine_audio)
        target_compile_definitions(engine_krom_wrapper_win32 PRIVATE KROM_WRAPPER_HAS_AUDIO=1)
    endif()
    if(TARGET engine_particles)
        target_link_libraries(engine_krom_wrapper_win32 PUBLIC engine_particles)
        target_compile_definitions(engine_krom_wrapper_win32 PRIVATE KROM_WRAPPER_HAS_PARTICLES=1)
    endif()
    if(TARGET engine_ui)
        target_link_libraries(engine_krom_wrapper_win32 PUBLIC engine_ui)
        target_compile_definitions(engine_krom_wrapper_win32 PRIVATE KROM_WRAPPER_HAS_UI=1)
    endif()
    krom_wrapper_add_2d(engine_krom_wrapper_win32)
endif()

if(TARGET engine_platform_glfw)
    add_library(engine_krom_wrapper_glfw STATIC
        src/app/KromWrapper.cpp
        src/app/KromAssetApi.cpp
        src/app/KromRenderApi.cpp
        src/app/KromPrefabSpawn.cpp
        src/app/KromProjectState.cpp
        src/app/KromEngineSetup.cpp
        src/app/KromEntityApi.cpp
        src/app/KromRenderSettings.cpp
        src/app/KromRuntimeMaterials.cpp
        src/app/KromSceneManager.cpp
        src/app/KromSurfaces.cpp)
    target_include_directories(engine_krom_wrapper_glfw
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    target_compile_definitions(engine_krom_wrapper_glfw PUBLIC KROM_APP_USE_GLFW_PLATFORM=1)
    target_link_libraries(engine_krom_wrapper_glfw
        PUBLIC
            engine_renderer_orchestration_layer
            engine_camera
            engine_forward
            engine_lighting
            engine_lit
            engine_unlit
            engine_pbr
            engine_mesh_renderer
            engine_render_features
            engine_animation
            engine_prefab
            engine_platform_glfw
            engine_script
            engine_text
            engine_physics_data
            engine_audio_data
            engine_particles_data
            engine_ui_data
    )
    if(TARGET engine_gltf)
        target_link_libraries(engine_krom_wrapper_glfw PUBLIC engine_gltf)
        target_compile_definitions(engine_krom_wrapper_glfw PUBLIC KROM_WRAPPER_HAS_GLTF=1)
    endif()
    target_link_libraries(engine_krom_wrapper_glfw PUBLIC engine_gameplay)
    if(TARGET engine_physics)
        target_link_libraries(engine_krom_wrapper_glfw PUBLIC engine_physics)
        target_compile_definitions(engine_krom_wrapper_glfw PRIVATE KROM_WRAPPER_HAS_PHYSICS=1)
    endif()
    if(TARGET engine_audio)
        target_link_libraries(engine_krom_wrapper_glfw PUBLIC engine_audio)
        target_compile_definitions(engine_krom_wrapper_glfw PRIVATE KROM_WRAPPER_HAS_AUDIO=1)
    endif()
    if(TARGET engine_particles)
        target_link_libraries(engine_krom_wrapper_glfw PUBLIC engine_particles)
        target_compile_definitions(engine_krom_wrapper_glfw PRIVATE KROM_WRAPPER_HAS_PARTICLES=1)
    endif()
    if(TARGET engine_ui)
        target_link_libraries(engine_krom_wrapper_glfw PUBLIC engine_ui)
        target_compile_definitions(engine_krom_wrapper_glfw PRIVATE KROM_WRAPPER_HAS_UI=1)
    endif()
    krom_wrapper_add_2d(engine_krom_wrapper_glfw)
endif()



set(KROM_PROJECT_SUPPORT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(KROM_ENGINE_RESOURCES_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(KROM_LICENSE_FILE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
include(cmake/KromProjectTargets.cmake)
if(KROM_BUILD_WEBGPU)
    add_subdirectory(addons/webgpu)
endif()
if(EMSCRIPTEN AND KROM_BUILD_WEBGPU)
    include(cmake/KromWebRuntime.cmake)
    return()
endif()

# All executables share bin/, so shaders/ and assets/ are copied once by a single
# target. A POST_BUILD copy per executable let parallel builds write the same files
# at the same time and fail.
#   shaders/ -> bin/shaders: engine shaders, needed by every executable; the editor
#              export ships this folder with the game.
#   assets/  -> bin/assets:  data of the example programs only.


# Third-party notices (licenses/) plus the KROM license next to the game runtime;
# the editor export copies this folder into the exported game.




# Spiel-Runtimes ausserhalb von Debug (Export): kein Konsolenfenster und die
# MSVC-Laufzeit-DLLs app-lokal neben der EXE, damit das Spiel ohne installiertes
# VC-Redist startet. Debug-Runtimes (Play aus dem Editor) behalten die Konsole.
if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    set(CMAKE_INSTALL_DEBUG_LIBRARIES FALSE)
    set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
    include(InstallRequiredSystemLibraries)
    set(KROM_MSVC_RUNTIME_DLLS ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
endif()



include(cmake/KromProjects.cmake)
krom_collect_projects(KROM_PROJECT_ROOTS)
# Written only after a successful generate, unlike CMakeCache.txt on failure.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/krom-project-root.txt"
    CONTENT "${KROM_PROJECT_ROOT}")

function(krom_resolve_project_script_root out_var)
    if(KROM_PROJECT_ROOT)
        set(${out_var} "${KROM_PROJECT_ROOT}" PARENT_SCOPE)
        return()
    endif()

    list(LENGTH KROM_PROJECT_ROOTS _krom_project_count)
    if(_krom_project_count EQUAL 1)
        list(GET KROM_PROJECT_ROOTS 0 _krom_project_root)
        set(${out_var} "${_krom_project_root}" PARENT_SCOPE)
    else()
        set(${out_var} "" PARENT_SCOPE)
    endif()
endfunction()





if(KROM_BUILD_EDITOR)
    foreach(_root IN LISTS KROM_PROJECT_ROOTS)
        krom_add_project_script_module("${_root}")
    endforeach()
endif()



function(krom_add_project_runtimes_for_backend platform_target backend_addon backend_define backend_id)
    foreach(_krom_project_root IN LISTS KROM_PROJECT_ROOTS)
        krom_read_project_runtime_target("${_krom_project_root}" _runtime_target)
        set(_target "krom_runtime_${_runtime_target}_${backend_id}")
        set(_output "${_runtime_target}_${backend_id}")
        krom_add_project_runtime(${_target} ${_output}
            ${platform_target} ${backend_addon} ${backend_define} "${_krom_project_root}")
    endforeach()
endfunction()

add_library(krom_editor_build_tools STATIC
    app/editor/BuildProcess.cpp
    app/editor/BuildTools.cpp)
target_include_directories(krom_editor_build_tools PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
configure_file(cmake/BuildTargetNames.hpp.in generated/BuildTargetNames.hpp @ONLY)
target_include_directories(krom_editor_build_tools PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated")

add_library(krom_editor_paths STATIC app/editor/EnginePaths.cpp)
target_include_directories(krom_editor_paths PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(krom_editor_paths PRIVATE
    KROM_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    KROM_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
if(KROM_BUILD_SDK)
    target_compile_definitions(krom_editor_paths PRIVATE KROM_SDK_BUILD_ID="${KROM_SDK_BUILD_ID}")
endif()
if(WIN32)
    target_link_libraries(krom_editor_paths PRIVATE Shell32 Ole32)
endif()

function(krom_add_editor target platform_target backend_addon backend_define)
    set(_editor_main app/editor/editor_main.cpp)
    if(ARGC GREATER 4)
        set(_editor_main "${ARGV4}")
    endif()
    add_executable(${target}
        app/KromEditorApp.cpp
        app/KromEditorAppMcp.cpp
        app/KromEditorAppMcpAnimation.cpp
        app/KromEditorAppMcpUi.cpp
        app/KromEditorAppMcpParticles.cpp
        app/KromEditorAppAssistant.cpp
        app/editor/AssistantProcess.cpp
        ${_editor_main}
        app/editor/EditorScene.cpp
        app/editor/ScriptModuleHost.cpp
        app/editor/EditorWin32Hook.cpp)
    if(WIN32)
        target_sources(${target} PRIVATE app/editor/resources/krom_editor.rc)
    endif()
    krom_apply_console_option(${target})
    if(MSVC AND "${backend_define}" STREQUAL "KROM_APP_BACKEND_VULKAN")
        # Incremental linking increases CPU frame time in the Vulkan editor's Debug build.
        target_link_options(${target} PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
    endif()
    target_link_libraries(${target} PRIVATE
        krom_editor_build_tools
        krom_editor_paths
        engine_renderer_orchestration_layer
        engine_camera
        engine_forward
        engine_debug_draw
        engine_particles
        engine_ui
        engine_lighting
        engine_mesh_renderer
        engine_pbr
        engine_unlit
        engine_lit
        engine_render_features
        engine_outline
        engine_animation
        engine_prefab
        engine_editor
        engine_mcp
        engine_ai_agent
        engine_script
        engine_gameplay
        ${platform_target}
    )
    if(TARGET engine_gltf)
        target_link_libraries(${target} PRIVATE engine_gltf)
    endif()
    if(TARGET engine_editor2d)
        target_link_libraries(${target} PRIVATE engine_editor2d)
    endif()
    krom_link_self_registering_addon(${target} ${backend_addon})
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/forward
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/debug_draw
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/pbr
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/gtao
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/contact_shadow
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/surface_cache
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/ssr
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/outline
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/animation
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/prefab
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/lit
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/gltf
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/dx11
        ${CMAKE_CURRENT_SOURCE_DIR}/addons/editor
    )
    target_compile_definitions(${target} PRIVATE ${backend_define}=1)
    target_compile_definitions(${target} PRIVATE
        KROM_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        KROM_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")

    if(${platform_target} STREQUAL "engine_platform_win32")
        target_compile_definitions(${target} PRIVATE KROM_APP_USE_WIN32_PLATFORM=1)
    elseif(${platform_target} STREQUAL "engine_platform_glfw")
        target_compile_definitions(${target} PRIVATE KROM_APP_USE_GLFW_PLATFORM=1)
    endif()

    # Project scripts come from krom_scripts_<project> (built and loaded at Play).

    krom_copy_assets(${target})
    if("${backend_define}" STREQUAL "KROM_APP_BACKEND_DX11")
        krom_copy_d3dcompiler(${target})
    endif()
endfunction()

function(krom_add_wrapper_example target platform_target backend_addon backend_define)
    krom_add_wrapper_example_src(${target} ${platform_target} ${backend_addon} ${backend_define} examples/load_3d_model.cpp)
endfunction()

function(krom_add_wrapper_example_src target platform_target backend_addon backend_define src)
    add_executable(${target} ${src})
    krom_apply_console_option(${target})
    if(${platform_target} STREQUAL "engine_platform_win32")
        target_link_libraries(${target} PRIVATE engine_krom_wrapper_win32)
    elseif(${platform_target} STREQUAL "engine_platform_glfw")
        target_link_libraries(${target} PRIVATE engine_krom_wrapper_glfw)
    endif()
    if(TARGET engine_dx11)
        krom_link_self_registering_addon(${target} engine_dx11)
    endif()
    if(TARGET engine_vulkan)
        krom_link_self_registering_addon(${target} engine_vulkan)
    endif()
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_compile_definitions(${target} PRIVATE ${backend_define}=1)
    # Standalone engine examples must not inherit scripts/defaults from the
    # editor's cached project selection. Project runtimes bind scripts explicitly.
    # Keep the generic scene-runtime sample's shipped DemoProject behavior.
    if("${src}" STREQUAL "examples/editor_scene_runtime.cpp" AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/projects/DemoProject/krom-project.json")
        krom_link_project_scripts(${target} "${CMAKE_CURRENT_SOURCE_DIR}/projects/DemoProject")
    endif()

    krom_copy_assets(${target})
    if("${backend_define}" STREQUAL "KROM_APP_BACKEND_DX11")
        krom_copy_d3dcompiler(${target})
    endif()
endfunction()

if(KROM_BUILD_DX11 AND TARGET engine_dx11 AND TARGET engine_platform_win32)
    if(KROM_BUILD_EDITOR AND TARGET engine_editor)
        krom_add_editor(krom_editor_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11)
    endif()
    krom_add_wrapper_example(load_3d_model_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11)
    krom_add_wrapper_example_src(adapter_enum_dx11    engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/adapter_enum.cpp)
    krom_add_wrapper_example_src(minimal_window_dx11  engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/minimal_window.cpp)
    krom_add_wrapper_example_src(textured_quad_dx11   engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/textured_quad.cpp)
    krom_add_wrapper_example_src(textured_cube_dx11   engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/textured_cube.cpp)
    krom_add_wrapper_example_src(ibl_sphere_dx11      engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/ibl_sphere.cpp)
    if(KROM_WITH_PROBES)
        krom_add_wrapper_example_src(reflection_probe_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/reflection_probe.cpp)
    endif()
    krom_add_wrapper_example_src(editor_scene_runtime_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/editor_scene_runtime.cpp)
    if(KROM_WITH_2D)
        krom_add_wrapper_example_src(sprite_2d_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/sprite_2d.cpp)
        krom_add_wrapper_example_src(snake_2d_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/snake_2d.cpp)
        krom_add_wrapper_example_src(detriz_2d_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/detriz_2d.cpp)
        krom_add_wrapper_example_src(physics_2d_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/physics_2d.cpp)
        krom_add_wrapper_example_src(world_2d_dx11 engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 examples/world_2d.cpp)
    endif()
    krom_add_project_runtimes_for_backend(engine_platform_win32 engine_dx11 KROM_APP_BACKEND_DX11 dx11)
endif()

if(KROM_BUILD_VULKAN AND TARGET engine_vulkan)
    if(TARGET engine_platform_win32 AND NOT (KROM_PREFER_GLFW_PLATFORM AND TARGET engine_platform_glfw))
        if(KROM_BUILD_EDITOR AND TARGET engine_editor)
            krom_add_editor(krom_editor_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN)
        endif()
        krom_add_wrapper_example(load_3d_model_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN)
        krom_add_wrapper_example_src(adapter_enum_vulkan   engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/adapter_enum.cpp)
        krom_add_wrapper_example_src(minimal_window_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/minimal_window.cpp)
        krom_add_wrapper_example_src(textured_quad_vulkan  engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/textured_quad.cpp)
        krom_add_wrapper_example_src(textured_cube_vulkan  engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/textured_cube.cpp)
        krom_add_wrapper_example_src(ibl_sphere_vulkan     engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/ibl_sphere.cpp)
        if(KROM_WITH_PROBES)
            krom_add_wrapper_example_src(reflection_probe_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/reflection_probe.cpp)
        endif()
        krom_add_wrapper_example_src(editor_scene_runtime_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/editor_scene_runtime.cpp)
        if(KROM_WITH_2D)
            krom_add_wrapper_example_src(sprite_2d_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/sprite_2d.cpp)
            krom_add_wrapper_example_src(snake_2d_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/snake_2d.cpp)
            krom_add_wrapper_example_src(detriz_2d_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/detriz_2d.cpp)
            krom_add_wrapper_example_src(physics_2d_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/physics_2d.cpp)
            krom_add_wrapper_example_src(world_2d_vulkan engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN examples/world_2d.cpp)
        endif()
        krom_add_project_runtimes_for_backend(engine_platform_win32 engine_vulkan KROM_APP_BACKEND_VULKAN vulkan)
    elseif(TARGET engine_platform_glfw)
        if(KROM_BUILD_EDITOR AND TARGET engine_editor)
            krom_add_editor(krom_editor_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN)
        endif()
        krom_add_wrapper_example(load_3d_model_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN)
        krom_add_wrapper_example_src(adapter_enum_vulkan   engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/adapter_enum.cpp)
        krom_add_wrapper_example_src(minimal_window_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/minimal_window.cpp)
        krom_add_wrapper_example_src(textured_quad_vulkan  engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/textured_quad.cpp)
        krom_add_wrapper_example_src(textured_cube_vulkan  engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/textured_cube.cpp)
        krom_add_wrapper_example_src(ibl_sphere_vulkan     engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/ibl_sphere.cpp)
        if(KROM_WITH_PROBES)
            krom_add_wrapper_example_src(reflection_probe_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/reflection_probe.cpp)
        endif()
        krom_add_wrapper_example_src(editor_scene_runtime_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/editor_scene_runtime.cpp)
        if(KROM_WITH_2D)
            krom_add_wrapper_example_src(sprite_2d_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/sprite_2d.cpp)
            krom_add_wrapper_example_src(snake_2d_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/snake_2d.cpp)
            krom_add_wrapper_example_src(detriz_2d_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/detriz_2d.cpp)
            krom_add_wrapper_example_src(physics_2d_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/physics_2d.cpp)
            krom_add_wrapper_example_src(world_2d_vulkan engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN examples/world_2d.cpp)
        endif()
        krom_add_project_runtimes_for_backend(engine_platform_glfw engine_vulkan KROM_APP_BACKEND_VULKAN vulkan)
    endif()
endif()

message(STATUS "===================================================")
message(STATUS "  KROM Engine v${PROJECT_VERSION}")
message(STATUS "  Build: ${CMAKE_BUILD_TYPE}")
message(STATUS "  Compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "===================================================")

# =============================================================================
# Tests
# =============================================================================
# Built with everything so it keeps compiling. Windows: run it by hand (it probes the
# real Visual Studio installation and builds a small project, which takes seconds).
add_executable(krom_build_tools_tests tests/test_build_tools.cpp)
target_link_libraries(krom_build_tools_tests PRIVATE krom_editor_build_tools)
if(NOT WIN32)
    # Linux: processes and the tools from PATH (CMake, Ninja, c++) take a few seconds.
    add_test(NAME build_tools COMMAND krom_build_tools_tests)
endif()

add_executable(krom_engine_paths_tests tests/test_engine_paths.cpp)
add_executable(krom_sdk_abi_tests tests/test_sdk_abi.cpp)
target_include_directories(krom_sdk_abi_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(krom_engine_paths_tests PRIVATE krom_editor_paths)
target_compile_definitions(krom_engine_paths_tests PRIVATE KROM_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")

if(KROM_BUILD_EDITOR AND KROM_BUILD_VULKAN AND TARGET engine_platform_win32 AND TARGET engine_vulkan)
    krom_add_editor(krom_editor_loading_tests engine_platform_win32 engine_vulkan
        KROM_APP_BACKEND_VULKAN tests/test_editor_loading_runtime.cpp)
    set_target_properties(krom_editor_loading_tests PROPERTIES EXCLUDE_FROM_ALL TRUE)
elseif(KROM_BUILD_EDITOR AND KROM_BUILD_VULKAN AND TARGET engine_platform_glfw AND TARGET engine_vulkan)
    krom_add_editor(krom_editor_loading_tests engine_platform_glfw engine_vulkan
        KROM_APP_BACKEND_VULKAN tests/test_editor_loading_runtime.cpp)
    set_target_properties(krom_editor_loading_tests PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()
foreach(_backend IN ITEMS vulkan dx11)
    if(TARGET krom_texture_encoder AND TARGET krom_editor_${_backend})
        add_dependencies(krom_editor_${_backend} krom_texture_encoder)
    endif()
endforeach()
foreach(_backend IN ITEMS dx11)
    if(TARGET krom_editor_${_backend} AND TARGET engine_platform_win32)
        string(TOUPPER "${_backend}" _backend_upper)
        krom_add_editor(krom_editor_loading_tests_${_backend} engine_platform_win32 engine_${_backend}
            KROM_APP_BACKEND_${_backend_upper} tests/test_editor_loading_runtime.cpp)
        set_target_properties(krom_editor_loading_tests_${_backend} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
endforeach()
# Optionaler Runtime-Integrationstest: braucht DX11, laeuft mit unsichtbarem Fenster.
if(KROM_BUILD_DX11 AND TARGET engine_krom_wrapper_win32 AND TARGET engine_dx11)
    add_executable(krom_scene_lifetime_tests EXCLUDE_FROM_ALL tests/test_runtime_scene_lifetime.cpp)
    target_link_libraries(krom_scene_lifetime_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_scene_lifetime_tests engine_dx11)
    add_executable(krom_script_spawn_tests EXCLUDE_FROM_ALL tests/test_runtime_script_spawn.cpp)
    target_link_libraries(krom_script_spawn_tests PRIVATE engine_krom_wrapper_win32)
    target_include_directories(krom_script_spawn_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/app)
    krom_link_self_registering_addon(krom_script_spawn_tests engine_dx11)
    add_executable(krom_scene_api_tests EXCLUDE_FROM_ALL tests/test_runtime_scene_api.cpp)
    target_link_libraries(krom_scene_api_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_scene_api_tests engine_dx11)
    add_executable(krom_entity_api_tests EXCLUDE_FROM_ALL tests/test_runtime_entity_api.cpp)
    target_link_libraries(krom_entity_api_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_entity_api_tests engine_dx11)
    add_executable(krom_asset_api_tests EXCLUDE_FROM_ALL tests/test_runtime_asset_api.cpp)
    target_link_libraries(krom_asset_api_tests PRIVATE engine_krom_wrapper_win32)
    target_include_directories(krom_asset_api_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/app)
    krom_link_self_registering_addon(krom_asset_api_tests engine_dx11)
    add_executable(krom_surface_tests EXCLUDE_FROM_ALL tests/test_runtime_surfaces.cpp)
    target_link_libraries(krom_surface_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_surface_tests engine_dx11)
    add_executable(krom_render_settings_tests EXCLUDE_FROM_ALL tests/test_runtime_render_settings.cpp)
    target_link_libraries(krom_render_settings_tests PRIVATE engine_krom_wrapper_win32)
    target_include_directories(krom_render_settings_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/app)
    krom_link_self_registering_addon(krom_render_settings_tests engine_dx11)
    add_executable(krom_engine_setup_tests EXCLUDE_FROM_ALL tests/test_runtime_engine_setup.cpp)
    target_link_libraries(krom_engine_setup_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_engine_setup_tests engine_dx11)
    if(KROM_BUILD_VULKAN AND TARGET engine_vulkan)
        krom_link_self_registering_addon(krom_engine_setup_tests engine_vulkan)
    endif()
    krom_copy_assets(krom_engine_setup_tests)
    add_executable(krom_project_state_tests EXCLUDE_FROM_ALL tests/test_runtime_project_state.cpp)
    target_link_libraries(krom_project_state_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_project_state_tests engine_dx11)
    add_executable(krom_prefab_spawn_tests EXCLUDE_FROM_ALL tests/test_runtime_prefab_spawn.cpp)
    target_link_libraries(krom_prefab_spawn_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_prefab_spawn_tests engine_dx11)
    add_executable(krom_render_api_tests EXCLUDE_FROM_ALL tests/test_runtime_render_api.cpp)
    target_link_libraries(krom_render_api_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_render_api_tests engine_dx11)
    add_executable(krom_runtime_material_tests EXCLUDE_FROM_ALL tests/test_runtime_materials.cpp)
    target_link_libraries(krom_runtime_material_tests PRIVATE engine_krom_wrapper_win32)
    krom_link_self_registering_addon(krom_runtime_material_tests engine_dx11)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/main.cpp)
add_executable(krom_tests
    tests/main.cpp
    tests/test_ecs.cpp
    tests/test_jobs.cpp
    tests/test_rendergraph.cpp
    tests/test_platform.cpp
    tests/test_serialization.cpp
    tests/test_assets_collision.cpp
    tests/test_events.cpp
    tests/test_module_system.cpp
    tests/test_animation.cpp
    tests/test_gltf_importer.cpp
    tests/test_script.cpp
    tests/test_text.cpp
    tests/test_ui.cpp
    tests/test_postprocess.cpp
    tests/test_meshlets.cpp)
if(NOT WIN32)
    # ctest runs build_tools: build it with the test targets (CI builds only krom_tests).
    add_dependencies(krom_tests krom_build_tools_tests)
endif()
# test_renderer.cpp has more sections than a plain object file holds (C1128 in Debug).
target_compile_options(krom_tests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)
# The example scripts and layouts of the game UI run in test_ui.cpp.
target_sources(krom_tests PRIVATE assets/examples/GameMenu.cpp assets/examples/HudExample.cpp assets/examples/NameEntry.cpp)
target_compile_definitions(krom_tests PRIVATE KROM_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}" KROM_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets/examples")
target_include_directories(krom_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/forward
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/null
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/pbr
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/unlit
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/lit
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/gltf
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/animation
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/prefab
    ${CMAKE_CURRENT_SOURCE_DIR}/addons/script
)

# Shader includes in tests fall back to bin/shaders (ShaderCompiler engine directory).
krom_copy_assets(krom_tests)

target_link_libraries(krom_tests PRIVATE
    engine_renderer_orchestration_layer
    engine_gameplay
    engine_camera
    engine_forward
    engine_lighting
    engine_mesh_renderer
    engine_pbr
    engine_unlit
    engine_lit
    engine_animation
    engine_prefab
    engine_script
    engine_text
    engine_outline
    engine_debug_draw
)
if(TARGET engine_editor AND TARGET engine_mcp AND TARGET engine_ai_agent)
    target_sources(krom_tests PRIVATE tests/test_prefab.cpp tests/test_script_module.cpp tests/test_editor_commands.cpp tests/test_editor_close.cpp tests/test_mcp.cpp tests/test_editor_assistant.cpp tests/test_ai_agent.cpp)
    target_link_libraries(krom_tests PRIVATE engine_editor engine_mcp engine_ai_agent)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_EDITOR=1)
endif()
if(TARGET engine_particles)
    target_sources(krom_tests PRIVATE tests/test_particles.cpp)
    target_link_libraries(krom_tests PRIVATE engine_particles)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_PARTICLES=1)
endif()
if(TARGET engine_sprite2d)
    target_sources(krom_tests PRIVATE tests/test_sprite2d.cpp tests/test_collision2d.cpp)
    target_link_libraries(krom_tests PRIVATE engine_sprite2d)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_SPRITE2D=1)
endif()
if(TARGET engine_editor2d AND TARGET engine_editor)
    target_sources(krom_tests PRIVATE tests/test_editor2d.cpp)
    target_link_libraries(krom_tests PRIVATE engine_editor2d)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_EDITOR2D=1)
endif()
if(TARGET engine_probes)
    target_sources(krom_tests PRIVATE tests/test_probes.cpp)
    target_link_libraries(krom_tests PRIVATE engine_probes)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_PROBES=1)
endif()
if(TARGET engine_shadow AND TARGET engine_contact_shadow AND TARGET engine_surface_cache AND TARGET engine_radiance_cascades)
    target_sources(krom_tests PRIVATE tests/test_gi.cpp tests/test_gi_adaptive_hemisphere.cpp)
    target_link_libraries(krom_tests PRIVATE engine_shadow engine_contact_shadow engine_surface_cache engine_radiance_cascades)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_GI=1)
    if(TARGET engine_ddgi)
        target_link_libraries(krom_tests PRIVATE engine_ddgi)
        set_property(SOURCE tests/test_gi.cpp APPEND PROPERTY COMPILE_DEFINITIONS KROM_TESTS_HAVE_DDGI=1)
    endif()
endif()
if(TARGET engine_shadow AND TARGET engine_contact_shadow AND TARGET engine_scene_bvh)
    target_sources(krom_tests PRIVATE tests/test_renderer.cpp)
    target_link_libraries(krom_tests PRIVATE engine_shadow engine_contact_shadow)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_RENDERER=1)
endif()
if(TARGET engine_hiz AND TARGET engine_ssr)
    target_sources(krom_tests PRIVATE tests/test_hiz.cpp)
    target_link_libraries(krom_tests PRIVATE engine_hiz engine_ssr)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_HIZ=1)
endif()
if(TARGET engine_scene_bvh AND TARGET engine_shadow)
    target_sources(krom_tests PRIVATE tests/test_alpha_cutout.cpp)
    target_link_libraries(krom_tests PRIVATE engine_scene_bvh engine_shadow)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_CUTOUT=1)
endif()
if(TARGET engine_hiz AND KROM_WITH_MESHLET_CULLING)
    target_sources(krom_tests PRIVATE tests/test_gpu_draw.cpp)
    target_link_libraries(krom_tests PRIVATE engine_hiz_core)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_GPU_DRAW=1)
endif()
if(TARGET engine_editor)
    target_sources(krom_tests PRIVATE app/editor/ScriptModuleHost.cpp)
    target_link_libraries(krom_tests PRIVATE krom_editor_build_tools)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_SCRIPT_MODULES=1)
    add_library(script_module_fixture SHARED tests/script_module_fixture/Fixture.cpp addons/script/ScriptModuleEntry.cpp)
    target_link_libraries(script_module_fixture PRIVATE engine_script)
    # The swap test checks the DLL's embedded PDB path in every configuration.
    if(MSVC)
        target_link_options(script_module_fixture PRIVATE /DEBUG:FULL)
    endif()
    target_compile_definitions(script_module_fixture PRIVATE KROM_HAS_GAME_SCRIPTS=1
        KROM_SCRIPT_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/tests/script_module_fixture")
    krom_script_module_options(script_module_fixture)
    add_dependencies(krom_tests script_module_fixture)
    add_library(script_module_preinit SHARED tests/script_module_fixture/Fixture.cpp addons/script/ScriptModuleEntry.cpp)
    target_link_libraries(script_module_preinit PRIVATE engine_script)
    target_compile_definitions(script_module_preinit PRIVATE KROM_HAS_GAME_SCRIPTS=1 FIXTURE_PREINIT=1)
    krom_script_module_options(script_module_preinit)
    add_library(script_module_bad_abi SHARED tests/script_module_fixture/BadAbi.cpp)
    target_link_libraries(script_module_bad_abi PRIVATE engine_script)
    krom_script_module_options(script_module_bad_abi)
    # Same file names as the project modules: no "lib" prefix on Linux.
    set_target_properties(script_module_fixture script_module_preinit script_module_bad_abi PROPERTIES PREFIX "")
    add_dependencies(krom_tests script_module_preinit script_module_bad_abi)
endif()
if(TARGET engine_gltf)
    target_link_libraries(krom_tests PRIVATE engine_gltf)
endif()
if(TARGET engine_audio)
    target_sources(krom_tests PRIVATE tests/test_audio.cpp)
    target_link_libraries(krom_tests PRIVATE engine_audio)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_AUDIO=1)
endif()
if(TARGET engine_physics)
    target_sources(krom_tests PRIVATE tests/test_physics.cpp)
    target_link_libraries(krom_tests PRIVATE engine_physics)
    target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_PHYSICS=1)
    if(TARGET engine_sprite2d)
        target_sources(krom_tests PRIVATE tests/test_physics2d.cpp)
        target_compile_definitions(krom_tests PRIVATE KROM_TESTS_HAVE_PHYSICS2D=1)
    endif()
endif()
add_test(NAME engine_suites COMMAND krom_tests)
if(WIN32)
    find_package(Python3 3.11 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_executable(krom_asset_reader_tests tests/test_asset_packages.cpp)
        target_link_libraries(krom_asset_reader_tests PRIVATE engine_core)
        add_dependencies(krom_tests krom_asset_reader_tests)
        add_test(NAME asset_packages COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_SOURCE_DIR}/tests/asset_reader_fixture.py" $<TARGET_FILE:krom_asset_reader_tests>)
    endif()
endif()
krom_link_self_registering_addon(krom_tests engine_null)
krom_link_self_registering_addon(krom_tests engine_dx11)
endif()

include(cmake/KromSdkInstall.cmake)
