add_library(engine_prefab STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/Prefab.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PrefabSerialization.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PrefabSynchronization.cpp
)

target_include_directories(engine_prefab
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/addons/prefab>
)

target_link_libraries(engine_prefab
    PUBLIC
        engine_camera
        engine_lighting
        engine_core
        engine_asset_pipeline
        engine_mesh_renderer
        engine_animation
        engine_script
        engine_physics_data
        engine_audio_data
        engine_particles_data
        engine_ui_data
        engine_postprocess
)
