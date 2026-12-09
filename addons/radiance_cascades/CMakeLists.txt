add_library(engine_radiance_cascades STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/RadianceCascadesFeature.cpp
)
target_include_directories(engine_radiance_cascades
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_radiance_cascades
    PUBLIC
        engine_core
        engine_rendergraph_layer
        engine_renderer_runtime_layer
        engine_surface_cache
)
