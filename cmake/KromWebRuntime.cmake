add_library(engine_krom_wrapper_web STATIC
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
target_include_directories(engine_krom_wrapper_web
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_definitions(engine_krom_wrapper_web PUBLIC KROM_APP_USE_WEB_PLATFORM=1)
target_link_libraries(engine_krom_wrapper_web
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

        engine_script
        engine_text
        engine_physics_data
        engine_audio_data
        engine_particles_data
        engine_ui_data
)
if(TARGET engine_gltf)
    target_link_libraries(engine_krom_wrapper_web PUBLIC engine_gltf)
    target_compile_definitions(engine_krom_wrapper_web PUBLIC KROM_WRAPPER_HAS_GLTF=1)
endif()
target_link_libraries(engine_krom_wrapper_web PUBLIC engine_gameplay)
if(TARGET engine_physics)
    target_link_libraries(engine_krom_wrapper_web PUBLIC engine_physics)
    target_compile_definitions(engine_krom_wrapper_web PRIVATE KROM_WRAPPER_HAS_PHYSICS=1)
endif()
if(TARGET engine_audio)
    target_link_libraries(engine_krom_wrapper_web PUBLIC engine_audio)
    target_compile_definitions(engine_krom_wrapper_web PRIVATE KROM_WRAPPER_HAS_AUDIO=1)
endif()
if(TARGET engine_particles)
    target_link_libraries(engine_krom_wrapper_web PUBLIC engine_particles)
    target_compile_definitions(engine_krom_wrapper_web PRIVATE KROM_WRAPPER_HAS_PARTICLES=1)
endif()
if(TARGET engine_ui)
    target_link_libraries(engine_krom_wrapper_web PUBLIC engine_ui)
    target_compile_definitions(engine_krom_wrapper_web PRIVATE KROM_WRAPPER_HAS_UI=1)
endif()
krom_wrapper_add_2d(engine_krom_wrapper_web)

# Offline conversion with the same CPU implementation as the Windows editor.
add_executable(krom_web_ibl EXCLUDE_FROM_ALL tools/web_ibl.cpp)
target_link_libraries(krom_web_ibl PRIVATE engine_environment_layer)
target_link_options(krom_web_ibl PRIVATE -O1 -sENVIRONMENT=node -sNODERAWFS=1
    -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=4194304 -sEXIT_RUNTIME=1)
set_target_properties(krom_web_ibl PROPERTIES SUFFIX ".js" JOB_POOL_LINK wasm_link)

add_subdirectory(addons/web_renderer)
target_link_libraries(engine_krom_wrapper_web PRIVATE engine_web_renderer)

function(web_game target source)
    add_executable(${target} "${source}" addons/webgpu/Launcher.cpp)
    set_source_files_properties("${source}" PROPERTIES COMPILE_DEFINITIONS "main=KromGameMain")
    add_dependencies(${target} krom_web_shaders)
    target_compile_definitions(${target} PRIVATE KROM_APP_BACKEND_WEBGPU)
    target_link_libraries(${target} PRIVATE engine_krom_wrapper_web)
    krom_link_self_registering_addon(${target} engine_webgpu)
    set_target_properties(${target} PROPERTIES SUFFIX ".html" JOB_POOL_LINK wasm_link)
    set(shell "${CMAKE_SOURCE_DIR}/templates/web/index.html")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${web_shaders} "${shell}")
    target_link_options(${target} PRIVATE -O1 "--shell-file=${shell}" "-sEXIT_RUNTIME=0"
      "--preload-file=${CMAKE_SOURCE_DIR}/templates/web/DejaVuSans.ttf@/fonts/DejaVuSans.ttf"
      ${ARGN})
    foreach(file IN LISTS web_shaders)
        get_filename_component(name "${file}" NAME)
        target_link_options(${target} PRIVATE "--preload-file=${file}@/${name}")
    endforeach()
endfunction()
web_game(sprite_2d_webgpu examples/sprite_2d.cpp "--preload-file=${CMAKE_SOURCE_DIR}/assets/sprite2d@/assets/sprite2d" "--preload-file=${CMAKE_SOURCE_DIR}/assets/krom.bmp@/assets/krom.bmp")
web_game(textured_cube_webgpu examples/textured_cube.cpp "--preload-file=${CMAKE_SOURCE_DIR}/assets/krom.bmp@/assets/krom.bmp")
if(TARGET engine_gltf)
    web_game(load_3d_model_webgpu examples/load_3d_model.cpp
        "--preload-file=${CMAKE_SOURCE_DIR}/assets/Dragon@/assets/Dragon"
        "--preload-file=${CMAKE_SOURCE_DIR}/assets/cobblestone_floor_09_diff_2k.png@/assets/cobblestone_floor_09_diff_2k.png")
endif()
if(KROM_WEB_PROJECT)
    # Only player resources belong to the executable. The exporter installs
    # the independent file_packager loader before the Emscripten bootstrap.
    web_game(krom examples/editor_scene_runtime.cpp)
    target_link_options(krom PRIVATE "-sEXPORTED_RUNTIME_METHODS=FS,addRunDependency,removeRunDependency")
    target_compile_definitions(krom PRIVATE KROM_WEB_PROJECT)
    krom_link_project_scripts(krom "${KROM_WEB_PROJECT}")
    # Restoring a source with an older timestamp must still invalidate its
    # own object. Other translation units keep their normal Ninja dependencies.
    get_target_property(_sources krom SOURCES)
    foreach(_source IN LISTS _sources)
        if(IS_ABSOLUTE "${_source}" AND _source MATCHES "[.](cpp|cxx)$" AND EXISTS "${_source}")
            file(SHA256 "${_source}" _revision)
            set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_DEFINITIONS
                "KROM_WEB_SOURCE_REVISION=rev_${_revision}")
        endif()
    endforeach()
endif()

web_game(webgpu_room_test tests/webgpu_room.cpp)
set_target_properties(webgpu_room_test PROPERTIES EXCLUDE_FROM_ALL TRUE)
