add_library(engine_scene_bvh STATIC AlphaMaterials.cpp SceneBvhFeature.cpp SkinnedBvhPass.cpp)
target_include_directories(engine_scene_bvh PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_scene_bvh PUBLIC engine_mesh_renderer engine_renderer_runtime_layer)
