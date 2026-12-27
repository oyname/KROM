set(KROM_EDITOR_LOCALES "${CMAKE_CURRENT_SOURCE_DIR}/locales")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${KROM_EDITOR_LOCALES}/de.json"
    "${KROM_EDITOR_LOCALES}/en.json")
file(READ "${KROM_EDITOR_LOCALES}/de.json" KROM_EDITOR_DE_CATALOG)
file(READ "${KROM_EDITOR_LOCALES}/en.json" KROM_EDITOR_EN_CATALOG)
foreach(catalog KROM_EDITOR_DE_CATALOG KROM_EDITOR_EN_CATALOG)
    # Keep each raw string literal below MSVC's per-literal limit.
    string(REPLACE "\n" "\n)krom_catalog\"\nR\"krom_catalog(" ${catalog} "${${catalog}}")
endforeach()
configure_file(locales/EditorCatalogs.hpp.in EditorCatalogs.hpp @ONLY)

add_library(engine_editor STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorFeature.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorCameraView.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorCommands.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorExchange.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorFileHistory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorFileNaming.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorLocalization.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorPreferences.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorUI.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorUIHierarchy.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorUIInspector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorUIProject.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorProfilerWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorUIViewport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorAssetBrowser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorScriptAssets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorMaterialLibrary.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorMaterialGraph.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorAnimationWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorAssistant.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorAssistantWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorModelClips.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorAnimationControllers.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorControllerGraph.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorUiElementCard.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorUiWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorParticleWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorParticleTemplates.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorParticleCurves.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorSerialization.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorExtension.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorPrefabWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorComponentClipboard.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorThumbnailCache.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EditorTheme.cpp
)
target_include_directories(engine_editor
    PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_compile_definitions(engine_editor
    PUBLIC
        KROM_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        KROM_BUILD_DIR="${CMAKE_BINARY_DIR}"
        KROM_CMAKE_COMMAND="${CMAKE_COMMAND}"
)
if(WIN32)
    # DPAPI for the assistant's API key in the editor preferences.
    target_link_libraries(engine_editor PRIVATE crypt32)
endif()
target_link_libraries(engine_editor
    PUBLIC
        engine_core
        engine_asset_pipeline
        engine_gltf
        engine_lit
        engine_pbr
        engine_unlit
        engine_prefab
        engine_mesh_renderer
        engine_renderer_api
        engine_renderer_runtime_layer
        engine_debug_draw
        engine_physics_data
        engine_audio_data
        engine_particles_data
        engine_ui_data
        engine_particles
        engine_animation
        engine_probes
)

set(KROM_IMGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/imgui")
if(EXISTS "${KROM_IMGUI_DIR}/imgui.h")
    set(KROM_IMGUI_BACKEND_DIR "${KROM_IMGUI_DIR}/backends")

    target_sources(engine_editor PRIVATE
        ${KROM_IMGUI_DIR}/imgui.cpp
        ${KROM_IMGUI_DIR}/imgui_draw.cpp
        ${KROM_IMGUI_DIR}/imgui_tables.cpp
        ${KROM_IMGUI_DIR}/imgui_widgets.cpp
    )
    target_compile_definitions(engine_editor PUBLIC KROM_EDITOR_HAS_IMGUI=1)
    target_include_directories(engine_editor PUBLIC
        $<BUILD_INTERFACE:${KROM_IMGUI_DIR}>
        $<BUILD_INTERFACE:${KROM_IMGUI_BACKEND_DIR}>
    )

    if(WIN32 AND EXISTS "${KROM_IMGUI_BACKEND_DIR}/imgui_impl_win32.cpp")
        target_sources(engine_editor PRIVATE
            ${KROM_IMGUI_BACKEND_DIR}/imgui_impl_win32.cpp
        )
        target_compile_definitions(engine_editor PUBLIC KROM_IMGUI_HAS_WIN32=1)
        message(STATUS "  Editor: ImGui Win32-Backend eingebunden")
    endif()

    if(KROM_USE_GLFW AND EXISTS "${KROM_IMGUI_BACKEND_DIR}/imgui_impl_glfw.cpp")
        find_path(GLFW_INCLUDE_DIR GLFW/glfw3.h)
        if(GLFW_INCLUDE_DIR)
            target_sources(engine_editor PRIVATE
                ${KROM_IMGUI_BACKEND_DIR}/imgui_impl_glfw.cpp
            )
            target_include_directories(engine_editor PRIVATE ${GLFW_INCLUDE_DIR})
            target_compile_definitions(engine_editor PUBLIC KROM_IMGUI_HAS_GLFW=1)
            message(STATUS "  Editor: ImGui GLFW-Backend eingebunden")
        endif()
    endif()

    if(KROM_BUILD_DX11 AND WIN32 AND EXISTS "${KROM_IMGUI_BACKEND_DIR}/imgui_impl_dx11.cpp")
        target_sources(engine_editor PRIVATE
            ${KROM_IMGUI_BACKEND_DIR}/imgui_impl_dx11.cpp
        )
        target_compile_definitions(engine_editor PUBLIC KROM_IMGUI_HAS_DX11=1)
        message(STATUS "  Editor: ImGui DX11-Backend eingebunden")
    endif()

    if(KROM_BUILD_VULKAN AND EXISTS "${KROM_IMGUI_BACKEND_DIR}/imgui_impl_vulkan.cpp")
        target_sources(engine_editor PRIVATE
            ${KROM_IMGUI_BACKEND_DIR}/imgui_impl_vulkan.cpp
        )
        find_package(Vulkan QUIET)
        if(Vulkan_FOUND)
            target_include_directories(engine_editor PRIVATE ${Vulkan_INCLUDE_DIRS})
        elseif(DEFINED ENV{VULKAN_SDK})
            target_include_directories(engine_editor PRIVATE "$ENV{VULKAN_SDK}/Include")
        endif()
        target_compile_definitions(engine_editor PUBLIC KROM_IMGUI_HAS_VULKAN=1)
        message(STATUS "  Editor: ImGui Vulkan-Backend eingebunden")
    endif()

    message(STATUS "  Editor: ImGui gefunden, UI-Panels aktiviert")
else()
    message(STATUS "  Editor: ImGui nicht gefunden (third_party/imgui/imgui.h fehlt), UI-Panels deaktiviert")
endif()
