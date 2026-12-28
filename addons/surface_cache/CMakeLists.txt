add_library(engine_surface_cache STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/SurfaceCacheFeature.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SurfaceCachePass.cpp
)
target_include_directories(engine_surface_cache
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_surface_cache
    PUBLIC
        engine_core
        engine_rendergraph_layer
        engine_renderer_runtime_layer
        engine_shader_layer
        engine_scene_bvh
        engine_lighting
)

option(KROM_VULKAN_GROUP_CELL_RAYS "Group visible surface-cache rays on Vulkan" OFF)
if(KROM_VULKAN_GROUP_CELL_RAYS)
    target_compile_definitions(engine_surface_cache PRIVATE KROM_VULKAN_GROUP_CELL_RAYS=1)
endif()
