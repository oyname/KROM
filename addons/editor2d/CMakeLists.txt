# 2D part of the editor (KROM_WITH_2D + editor): sprite and camera 2D in the
# inspector, sprite editor, sorting layers, drawing and picking in the views.
# The editor itself knows nothing of it; it comes in as an IEditorExtension.
add_library(engine_editor2d STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/Editor2DExtension.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Editor2DInspector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Editor2DColliderInspector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Editor2DColliderEdit.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Editor2DBodyInspector.cpp
    Editor2DTilemap.cpp
    Editor2DLightInspector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Editor2DSpriteEditor.cpp
)
target_include_directories(engine_editor2d
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_editor2d
    PUBLIC
        engine_editor
        engine_sprite2d
)
target_compile_definitions(engine_editor2d PUBLIC KROM_EDITOR_HAS_2D=1)
# Rigidbody 2D runs in the game's physics (Jolt); without it the card says so.
if(KROM_WITH_PHYSICS)
    target_compile_definitions(engine_editor2d PRIVATE KROM_EDITOR2D_HAS_PHYSICS=1)
endif()
