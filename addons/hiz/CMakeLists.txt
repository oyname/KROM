add_library(engine_hiz STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/HiZ.cpp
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
        engine_core
        engine_rendergraph_layer
        engine_renderer_runtime_layer
        engine_shader_layer
        engine_forward
)
