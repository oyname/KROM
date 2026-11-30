# engine_mcp: Model Context Protocol server for the editor (HTTP on 127.0.0.1,
# JSON-RPC, tool queue pumped by the main thread) plus PNG encoding for
# screenshots. Editor only; never linked into exported games.
add_library(engine_mcp STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/McpServer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/McpImage.cpp
)
target_include_directories(engine_mcp
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_mcp
    PUBLIC
        engine_core
)
if(WIN32)
    target_link_libraries(engine_mcp PRIVATE ws2_32)
endif()
