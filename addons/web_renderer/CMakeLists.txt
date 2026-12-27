add_library(engine_web_renderer STATIC Scene.cpp Quality.cpp ../shadow/ShadowViewBuilder.cpp)
target_include_directories(engine_web_renderer PUBLIC "${CMAKE_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/include")
target_link_libraries(engine_web_renderer PRIVATE krom_webgpu_api engine_renderer_orchestration_layer
    engine_mesh_renderer engine_sprite2d engine_ui_data engine_text engine_animation engine_forward)
