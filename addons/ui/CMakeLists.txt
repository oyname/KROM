# engine_ui_data: layout files, solver, components and draw lists, without GPU.
add_library(engine_ui_data STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/UiDrawList.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/UiEdit.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/UiImageLibrary.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/UiLayout.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/UiMenuControl.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/UiSerialization.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/UiSystem.cpp
)
target_include_directories(engine_ui_data
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_ui_data
    PUBLIC
        engine_core
        engine_font
        engine_asset_pipeline
)

# engine_ui: drawing; optional via KROM_WITH_UI. Without it layouts are loaded but
# not drawn.
if(NOT KROM_WITH_UI)
    return()
endif()
add_library(engine_ui STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/UiRenderer.cpp
)
target_include_directories(engine_ui
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_ui
    PUBLIC
        engine_ui_data
        engine_renderer_api
        engine_shader_layer
        engine_asset_pipeline
)
