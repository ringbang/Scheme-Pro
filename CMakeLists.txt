cmake_minimum_required(VERSION 3.20)
project(SchemePro LANGUAGES CXX)

# Default to Release when no build type is passed (avoids TLE on tail-recursion tests)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# C++ standard and compiler baseline settings
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile_commands.json for IDE and language server support
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Define compiler warnings before attaching them to any target
if(MSVC)
    set(SCHEME_WARNING_FLAGS /W4)
else()
    set(SCHEME_WARNING_FLAGS -Wall -Wextra)
endif()

# Core utility library
add_library(UTILITY
    src/Exception.cpp
    src/Frame.cpp
    src/Datum.cpp
)
target_include_directories(UTILITY PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(UTILITY PRIVATE ${SCHEME_WARNING_FLAGS})

# Scheme interpreter library (depends on UTILITY)
add_library(SCHEME_LIB
    src/Reader.cpp
    src/Analyzer.cpp
    src/Evaluator.cpp
    src/Expander.cpp
)
target_include_directories(SCHEME_LIB PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(SCHEME_LIB PUBLIC
    UTILITY
)
target_compile_options(SCHEME_LIB PRIVATE ${SCHEME_WARNING_FLAGS})

# Main interpreter executable (depends on SCHEME_LIB)
add_executable(SCHEME_INT
    src/main.cpp
)
target_link_libraries(SCHEME_INT PRIVATE
    SCHEME_LIB
)
target_compile_options(SCHEME_INT PRIVATE ${SCHEME_WARNING_FLAGS})

# OJ driver executable placed in repository root
add_executable(code
    src/oj_main.cpp
)
target_link_libraries(code PRIVATE
    SCHEME_LIB
)
target_compile_options(code PRIVATE ${SCHEME_WARNING_FLAGS})
set_target_properties(code PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)