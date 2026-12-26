# 2D addon (KROM_WITH_2D). Without it the engine has no 2D at all; scenes with
# sprites still load, their components are kept as unknown data.
#
# engine_sprite2d_data: components, sheets, serialization, sorting/batching,
# animation, 2D collision and the 2D camera math, without GPU (tests, tools).
add_library(engine_sprite2d_data STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/SpriteSheet.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Tilemap2D.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Shadow2D.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SpriteSerialization.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SpriteBatch.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Camera2D.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SpriteAnimation.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Collision2D.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Collision2DShapes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Physics2D.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Sprite2DScriptService.cpp
)
target_include_directories(engine_sprite2d_data
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_sprite2d_data
    PUBLIC
        engine_core
)

# engine_sprite2d: drawing in the late scene pass (DX11 and Vulkan).
add_library(engine_sprite2d STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/SpriteRenderer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SpriteView.cpp
)
target_include_directories(engine_sprite2d
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_sprite2d
    PUBLIC
        engine_sprite2d_data
        engine_renderer_api
        engine_shader_layer
        engine_asset_pipeline
)
