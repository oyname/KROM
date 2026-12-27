add_library(engine_ddgi STATIC DdgiFeature.cpp)
target_include_directories(engine_ddgi PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>)
target_link_libraries(engine_ddgi PUBLIC engine_surface_cache)
