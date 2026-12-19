# engine_hiz_core: pyramid build and layout (used by forward for occlusion culling).
# engine_hiz: the render feature (build pass per view, debug view).
add_library(engine_hiz_core STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/HiZ.cpp
)
target_include_directories(engine_hiz_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_hiz_core
    PUBLIC
        engine_core
        engine_renderer_runtime_layer
        engine_shader_layer
)

if(NOT KROM_WITH_HIZ)
    return()
endif()
add_library(engine_hiz STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/HiZFeature.cpp
)
target_include_directories(engine_hiz
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_hiz
    PUBLIC
        engine_hiz_core
        engine_rendergraph_layer
)
