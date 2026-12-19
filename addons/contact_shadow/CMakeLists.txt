add_library(engine_contact_shadow STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/ContactShadowFeature.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ContactShadowPass.cpp
)
target_include_directories(engine_contact_shadow
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_contact_shadow
    PUBLIC
        engine_core
        engine_rendergraph_layer
        engine_renderer_runtime_layer
        engine_shader_layer
        engine_lighting
)
if(TARGET engine_scene_bvh)
    target_link_libraries(engine_contact_shadow PUBLIC engine_scene_bvh)
else()
    target_compile_definitions(engine_contact_shadow PRIVATE KROM_NO_SCENE_BVH=1)
endif()
