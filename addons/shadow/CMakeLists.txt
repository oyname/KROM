add_library(engine_shadow STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowFeature.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowAtlasCache.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowExtraction.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowAtlasLayout.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowMaskChannels.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowDenoise.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowViewBuilder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ShadowCasterCulling.cpp
)
target_include_directories(engine_shadow
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_shadow
    PUBLIC
        engine_core
        engine_rendergraph_layer
        engine_renderer_runtime_layer
        engine_shader_layer
        engine_material_layer
        engine_lighting
        engine_mesh_renderer
)
if(TARGET engine_scene_bvh)
    target_link_libraries(engine_shadow PUBLIC engine_scene_bvh)
else()
    target_compile_definitions(engine_shadow PRIVATE KROM_NO_SCENE_BVH=1)
endif()
