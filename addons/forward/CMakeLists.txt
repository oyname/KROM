add_library(engine_forward STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/ForwardFeature.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ForwardPlusLighting.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ForwardSmaa.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ForwardAutoExposure.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ForwardTaa.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/GpuOcclusion.cpp
)
target_include_directories(engine_forward
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
            $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
            $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_forward
    PUBLIC
        engine_rendergraph_layer
        engine_renderer_runtime_layer
        engine_shader_layer
        engine_material_layer
        engine_hiz_core
)
if(KROM_WITH_MESHLET_CULLING)
    target_sources(engine_forward PRIVATE MeshletCull.cpp)
else()
    target_compile_definitions(engine_forward PRIVATE KROM_NO_MESHLET_CULLING=1)
endif()
