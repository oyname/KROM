# engine_ai_agent: assistant backend for servers with the OpenAI chat
# completions API (OpenAI, Ollama, LM Studio, llama.cpp, ...). Knows neither
# the editor nor MCP: tools come in through a JSON-RPC callback. Editor only;
# never linked into exported games.
add_library(engine_ai_agent STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/HttpClient.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/OpenAiAgent.cpp
)
target_include_directories(engine_ai_agent
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
)
target_link_libraries(engine_ai_agent
    PUBLIC
        engine_core
)
if(WIN32)
    target_link_libraries(engine_ai_agent PRIVATE winhttp)
endif()
